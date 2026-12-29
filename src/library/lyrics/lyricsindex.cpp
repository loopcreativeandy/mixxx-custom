#include "library/lyrics/lyricsindex.h"

#include <QFileInfo>
#include <QRegularExpression>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QUuid>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <unordered_set>
#include <utility>

#include "library/queryutil.h"
#include "util/fpclassify.h"
#include "util/logger.h"

namespace {

const mixxx::Logger kLogger("LyricsIndex");

const QString kFileName = QStringLiteral("lyrics.sqlite");
// [Lyrics] settings, read from mixxx.cfg; all have working defaults.
const QString kConfigGroup = QStringLiteral("[Lyrics]");
const QString kConfigIndexPath = QStringLiteral("index_path");
const QString kConfigMinScore = QStringLiteral("min_score");
const QString kConfigMinResults = QStringLiteral("min_results");
const QString kConfigMaxResults = QStringLiteral("max_results");

// Tuned on a real DJ library with a prototype of the same formula: a misheard
// line scored its song 87.6 and the next one 76.7; about ten songs reached 70.
constexpr double kDefaultMinScore = 70.0;
constexpr int kDefaultMinResults = 15;
constexpr int kDefaultMaxResults = 300;
/// Below this the edit-distance match is noise (any text holds a stretch a few edits
/// away from a short query), so the fuzzy tier stays out and only words count.
constexpr double kFuzzyFloor = 60.0;
/// Fuzzy tier = kFuzzyWeight * edit score + kFuzzyWordBonus * word share. The word part
/// separates "as long as you're cool" from "as long as I could" - same edit count, but
/// only one of them holds the long word "cool".
constexpr double kFuzzyWeight = 0.7;
constexpr double kFuzzyWordBonus = 30.0;
constexpr double kFuzzyMax = 99.0;
/// Lines looked at together for the word tier: a phrase often wraps.
constexpr int kWordWindowLines = 3;
constexpr qint64 kMappingMaxAgeMs = 1000;

/// Letters that NFKD does not split into base letter + accent.
const char* foldSpecial(char16_t u) {
    switch (u) {
    case 0x00DF: // ß
        return "ss";
    case 0x00E6: // æ
    case 0x00C6:
        return "ae";
    case 0x00F8: // ø
    case 0x00D8:
        return "o";
    case 0x0153: // œ
    case 0x0152:
        return "oe";
    case 0x0142: // ł
    case 0x0141:
        return "l";
    default:
        return nullptr;
    }
}

std::vector<std::string> splitWords(const std::string& folded) {
    std::vector<std::string> words;
    size_t start = 0;
    while (start < folded.size()) {
        size_t end = folded.find(' ', start);
        if (end == std::string::npos) {
            end = folded.size();
        }
        if (end > start) {
            words.push_back(folded.substr(start, end - start));
        }
        start = end + 1;
    }
    return words;
}

int lineAtOffset(const std::vector<int>& lineStarts, int offset) {
    const auto it = std::upper_bound(lineStarts.begin(), lineStarts.end(), offset);
    return std::max(0, static_cast<int>(it - lineStarts.begin()) - 1);
}

QString joinLines(const QStringList& lines, int first, int last) {
    first = std::clamp(first, 0, static_cast<int>(lines.size()) - 1);
    last = std::clamp(last, first, static_cast<int>(lines.size()) - 1);
    return lines.mid(first, last - first + 1).join(QStringLiteral(" / "));
}

} // anonymous namespace

LyricsIndex::LyricsIndex(UserSettingsPointer pConfig)
        : m_pConfig(std::move(pConfig)),
          m_pTrackCollectionManager(nullptr),
          m_loadAttempted(false),
          m_loaded(false),
          m_useTestLibrary(false),
          m_mappingValid(false),
          m_libraryTrackCount(0),
          m_matchedCount(0) {
}

double LyricsIndex::minScore() const {
    const double value = m_pConfig
            ? m_pConfig->getValue(ConfigKey(kConfigGroup, kConfigMinScore), kDefaultMinScore)
            : kDefaultMinScore;
    // util_isfinite() first: under -ffast-math a NaN passes a plain range test.
    if (util_isfinite(value) && value >= 0.0 && value <= 100.0) {
        return value;
    }
    return kDefaultMinScore;
}

int LyricsIndex::minResults() const {
    const int value = m_pConfig
            ? m_pConfig->getValue(ConfigKey(kConfigGroup, kConfigMinResults), kDefaultMinResults)
            : kDefaultMinResults;
    return std::clamp(value, 0, 1000);
}

int LyricsIndex::maxResults() const {
    const int value = m_pConfig
            ? m_pConfig->getValue(ConfigKey(kConfigGroup, kConfigMaxResults), kDefaultMaxResults)
            : kDefaultMaxResults;
    return std::clamp(value, 1, 5000);
}

// ------------------------------------------------------------------ folding

std::string LyricsIndex::fold(const QString& text) {
    // Contraction endings go first, while the apostrophe is still there to anchor
    // them: "I'm" and "you're" both reduce to the pronoun, so a misheard pronoun
    // costs as little as possible.
    static const QRegularExpression kEnding(
            QStringLiteral("['’`´](m|re|s|ll|ve|d)\\b"),
            QRegularExpression::CaseInsensitiveOption |
                    QRegularExpression::UseUnicodePropertiesOption);
    QString stripped = text;
    stripped.replace(kEnding, QString());
    const QString decomposed = stripped.normalized(QString::NormalizationForm_KD);

    std::string out;
    out.reserve(static_cast<size_t>(decomposed.size()));
    bool lastWasSpace = true; // no leading space
    const auto putSpace = [&] {
        if (!lastWasSpace) {
            out.push_back(' ');
            lastWasSpace = true;
        }
    };
    for (const QChar ch : decomposed) {
        const char16_t u = ch.unicode();
        if (u < 128) {
            const char c = static_cast<char>(u);
            if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
                out.push_back(c);
                lastWasSpace = false;
            } else if (c >= 'A' && c <= 'Z') {
                out.push_back(static_cast<char>(c - 'A' + 'a'));
                lastWasSpace = false;
            } else {
                putSpace();
            }
        } else if (ch.isMark()) {
            continue; // the accent NFKD split off
        } else if (const char* pSpecial = foldSpecial(u)) {
            out.append(pSpecial);
            lastWasSpace = false;
        } else if (ch.isLetterOrNumber()) {
            continue; // other scripts: dropped, like the box-side search.py
        } else {
            putSpace();
        }
    }
    if (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    return out;
}

LyricsIndex::Song LyricsIndex::makeSong(const QStringList& lines, bool heard) {
    Song song;
    song.lines = lines;
    song.heard = heard;
    for (const QString& line : lines) {
        const std::string folded = fold(line);
        if (!song.text.empty()) {
            song.text.push_back(' ');
        }
        song.lineStarts.push_back(static_cast<int>(song.text.size()));
        song.text.append(folded);
        song.lineWords.push_back(splitWords(folded));
    }
    return song;
}

// ------------------------------------------------------------------ matching

int LyricsIndex::bestSubstringDistance(
        const std::string& pattern, const std::string& text, int* pEnd) {
    const int m = static_cast<int>(pattern.size());
    const int n = static_cast<int>(text.size());
    int best = m;
    int bestEnd = 0;
    if (m == 0) {
        if (pEnd) {
            *pEnd = 0;
        }
        return 0;
    }
    if (m <= 64) {
        // Myers' bit-parallel edit distance in its search form (Hyyrö 2003): row 0 is
        // all zeros, so a match may start anywhere in the text. One machine word per
        // text character instead of a full DP row.
        std::array<uint64_t, 256> peq{};
        for (int i = 0; i < m; ++i) {
            peq[static_cast<unsigned char>(pattern[static_cast<size_t>(i)])] |= uint64_t{1} << i;
        }
        const uint64_t high = uint64_t{1} << (m - 1);
        uint64_t pv = ~uint64_t{0};
        uint64_t mv = 0;
        int score = m;
        for (int j = 0; j < n; ++j) {
            const uint64_t eq = peq[static_cast<unsigned char>(text[static_cast<size_t>(j)])];
            const uint64_t xv = eq | mv;
            const uint64_t xh = (((eq & pv) + pv) ^ pv) | eq;
            uint64_t ph = mv | ~(xh | pv);
            uint64_t mh = pv & xh;
            if (ph & high) {
                ++score;
            } else if (mh & high) {
                --score;
            }
            ph <<= 1;
            mh <<= 1;
            pv = mh | ~(xv | ph);
            mv = ph & xv;
            if (score < best) {
                best = score;
                bestEnd = j + 1;
            }
        }
    } else {
        // Long queries: the plain DP, same semantics.
        std::vector<int> prev(static_cast<size_t>(m) + 1);
        std::vector<int> cur(static_cast<size_t>(m) + 1);
        for (int i = 0; i <= m; ++i) {
            prev[static_cast<size_t>(i)] = i;
        }
        for (int j = 0; j < n; ++j) {
            cur[0] = 0;
            for (int i = 1; i <= m; ++i) {
                const int sub = prev[static_cast<size_t>(i - 1)] +
                        (pattern[static_cast<size_t>(i - 1)] != text[static_cast<size_t>(j)]
                                        ? 1
                                        : 0);
                cur[static_cast<size_t>(i)] = std::min({prev[static_cast<size_t>(i)] + 1,
                        cur[static_cast<size_t>(i - 1)] + 1,
                        sub});
            }
            if (cur[static_cast<size_t>(m)] < best) {
                best = cur[static_cast<size_t>(m)];
                bestEnd = j + 1;
            }
            std::swap(prev, cur);
        }
    }
    if (pEnd) {
        *pEnd = bestEnd;
    }
    return best;
}

double LyricsIndex::scoreSong(const Song& song, const std::string& foldedQuery, QString* pLine) {
    if (foldedQuery.empty() || song.lines.isEmpty()) {
        return 0.0;
    }
    // Tier 1: the exact phrase, on word boundaries.
    {
        const std::string haystack = " " + song.text + " ";
        const size_t pos = haystack.find(" " + foldedQuery + " ");
        if (pos != std::string::npos) {
            if (pLine) {
                const int first = lineAtOffset(song.lineStarts, static_cast<int>(pos));
                const int last = lineAtOffset(song.lineStarts,
                        static_cast<int>(pos + foldedQuery.size()) - 1);
                *pLine = joinLines(song.lines, first, last);
            }
            return 100.0;
        }
    }

    // Word share per window of up to kWordWindowLines lines, weighted by word length:
    // finding "cool" says more than finding "i".
    std::vector<std::string> queryWords = splitWords(foldedQuery);
    {
        std::unordered_set<std::string> seen;
        queryWords.erase(std::remove_if(queryWords.begin(),
                                 queryWords.end(),
                                 [&seen](const std::string& w) {
                                     return !seen.insert(w).second;
                                 }),
                queryWords.end());
    }
    double totalWeight = 0.0;
    for (const auto& w : queryWords) {
        totalWeight += static_cast<double>(w.size());
    }
    const int lineCount = static_cast<int>(song.lineWords.size());
    std::vector<std::vector<bool>> present(static_cast<size_t>(lineCount));
    for (int l = 0; l < lineCount; ++l) {
        const auto& words = song.lineWords[static_cast<size_t>(l)];
        auto& row = present[static_cast<size_t>(l)];
        row.resize(queryWords.size());
        for (size_t q = 0; q < queryWords.size(); ++q) {
            row[q] = std::find(words.begin(), words.end(), queryWords[q]) != words.end();
        }
    }
    const auto windowShare = [&](int first) {
        double weight = 0.0;
        for (size_t q = 0; q < queryWords.size(); ++q) {
            for (int l = first; l < std::min(first + kWordWindowLines, lineCount); ++l) {
                if (present[static_cast<size_t>(l)][q]) {
                    weight += static_cast<double>(queryWords[q].size());
                    break;
                }
            }
        }
        return totalWeight > 0.0 ? weight / totalWeight : 0.0;
    };
    double bestShare = 0.0;
    int bestShareLine = 0;
    for (int l = 0; l < lineCount; ++l) {
        const double share = windowShare(l);
        if (share > bestShare) {
            bestShare = share;
            bestShareLine = l;
        }
    }

    // Tier 2: the fuzzy phrase.
    int end = 0;
    const int distance = bestSubstringDistance(foldedQuery, song.text, &end);
    const double editScore = 100.0 *
            (1.0 - static_cast<double>(distance) / static_cast<double>(foldedQuery.size()));
    double fuzzy = 0.0;
    int fuzzyFirst = 0;
    int fuzzyLast = 0;
    if (editScore >= kFuzzyFloor) {
        // Where the match starts: the same search run backwards from its end, over a
        // window twice the query length (a match is never longer than that). Using
        // end - query length instead puts a match that is longer than the query
        // ("you are" for "I'm") on the line before.
        const int m = static_cast<int>(foldedQuery.size());
        const int windowStart = std::max(0, end - 2 * m);
        const std::string reversedPattern(foldedQuery.rbegin(), foldedQuery.rend());
        const std::string reversedWindow(song.text.rbegin() +
                        static_cast<std::ptrdiff_t>(song.text.size() - end),
                song.text.rbegin() +
                        static_cast<std::ptrdiff_t>(song.text.size() - windowStart));
        int reversedEnd = 0;
        bestSubstringDistance(reversedPattern, reversedWindow, &reversedEnd);
        const int start = std::max(0, end - reversedEnd);
        fuzzyFirst = lineAtOffset(song.lineStarts, start);
        fuzzyLast = lineAtOffset(song.lineStarts, std::max(start, end - 1));
        // The word share of the lines the phrase sits in, not the song's best window.
        fuzzy = std::min(kFuzzyMax,
                kFuzzyWeight * editScore + kFuzzyWordBonus * windowShare(fuzzyFirst));
    }

    // Tier 3: words only.
    const double words = kWordTierMax * bestShare;

    if (fuzzy <= 0.0 && words <= 0.0) {
        return 0.0;
    }
    if (fuzzy >= words) {
        if (pLine) {
            *pLine = joinLines(song.lines, fuzzyFirst, fuzzyLast);
        }
        return fuzzy;
    }
    if (pLine) {
        // Only the lines of the window that hold a query word.
        int first = -1;
        int last = bestShareLine;
        for (int l = bestShareLine; l < std::min(bestShareLine + kWordWindowLines, lineCount);
                ++l) {
            const auto& row = present[static_cast<size_t>(l)];
            if (std::find(row.begin(), row.end(), true) != row.end()) {
                if (first < 0) {
                    first = l;
                }
                last = l;
            }
        }
        *pLine = joinLines(song.lines, first < 0 ? bestShareLine : first, last);
    }
    return words;
}

// ------------------------------------------------------------------ loading

// static
QString LyricsIndex::findFile(const UserSettingsPointer& pConfig,
        TrackCollectionManager* pTrackCollectionManager) {
    return SidecarPathMatcher::findFile(pConfig,
            pTrackCollectionManager,
            kFileName,
            kConfigGroup,
            kConfigIndexPath);
}

bool LyricsIndex::load(const QString& filePath) {
    m_songs.clear();
    m_paths.clear();
    m_filePath = filePath;
    m_fileModified = QDateTime();
    m_error.clear();
    m_builtAt.clear();
    m_mappingValid = false;

    if (filePath.isEmpty()) {
        m_error = QObject::tr("No music library directory is configured.");
        return false;
    }
    const QFileInfo info(filePath);
    if (!info.exists()) {
        m_error = QObject::tr("No lyrics file found (lyrics.sqlite) - run a box sync.");
        return false;
    }
    m_fileModified = info.lastModified();

    const QString connectionName = QStringLiteral("lyrics-") + QUuid::createUuid().toString();
    bool ok = false;
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connectionName);
        db.setDatabaseName(filePath);
        db.setConnectOptions(QStringLiteral("QSQLITE_OPEN_READONLY"));
        if (!db.open()) {
            m_error = QObject::tr("The lyrics file could not be opened.");
            kLogger.warning() << "Failed to open:" << db.lastError().text();
        } else {
            QSqlQuery meta(db);
            if (meta.exec(QStringLiteral("SELECT key, value FROM meta"))) {
                while (meta.next()) {
                    if (meta.value(0).toString() == QLatin1String("built_at")) {
                        m_builtAt = meta.value(1).toString();
                    }
                }
            }
            QSqlQuery query(db);
            query.setForwardOnly(true);
            if (!query.exec(QStringLiteral("SELECT rel_path, src, lyrics FROM tracks"))) {
                m_error = QObject::tr("The lyrics file is unreadable.");
                LOG_FAILED_QUERY(query);
            } else {
                while (query.next()) {
                    const QStringList lines = query.value(2).toString().split(
                            QChar('\n'), Qt::SkipEmptyParts);
                    if (lines.isEmpty()) {
                        continue;
                    }
                    m_paths.addEntry(query.value(0).toString());
                    m_songs.push_back(makeSong(lines,
                            query.value(1).toString() == QLatin1String("whisper")));
                }
                ok = !m_songs.empty();
                if (!ok) {
                    m_error = QObject::tr("The lyrics file is empty.");
                }
            }
        }
    }
    QSqlDatabase::removeDatabase(connectionName);
    if (ok) {
        kLogger.info() << "Loaded lyrics of" << m_songs.size() << "songs from" << filePath;
    }
    return ok;
}

bool LyricsIndex::ensureLoaded() {
    if (m_loadAttempted && m_loaded && !m_useTestLibrary) {
        // The box sync may have swapped in a newer file since.
        const QFileInfo info(m_filePath);
        if (!info.exists() || info.lastModified() != m_fileModified) {
            m_loadAttempted = false;
        }
    }
    if (m_loadAttempted) {
        return m_loaded;
    }
    m_loadAttempted = true;
    m_loaded = load(findFile(m_pConfig, m_pTrackCollectionManager));
    return m_loaded;
}

bool LyricsIndex::openForTesting(const QString& filePath) {
    m_loadAttempted = true;
    m_loaded = load(filePath);
    return m_loaded;
}

void LyricsIndex::setLibraryTracksForTesting(const QList<LibraryTrack>& tracks) {
    m_useTestLibrary = true;
    m_testLibraryTracks = tracks;
    m_mappingValid = false;
}

void LyricsIndex::invalidate() {
    m_loadAttempted = false;
    m_loaded = false;
    m_mappingValid = false;
}

void LyricsIndex::ensureLibraryMapping() {
    if (m_mappingValid && m_mappingAge.isValid() && m_mappingAge.elapsed() < kMappingMaxAgeMs) {
        return;
    }
    const QList<LibraryTrack> tracks = m_useTestLibrary
            ? m_testLibraryTracks
            : SidecarPathMatcher::readLibraryTracks(m_pTrackCollectionManager);
    m_trackIdsByRow.clear();
    m_trackIdsByRow.resize(m_paths.entryCount());
    m_libraryTrackCount = tracks.size();
    m_matchedCount = 0;
    const auto matches = m_paths.match(tracks);
    for (const auto& [trackId, row] : matches) {
        m_trackIdsByRow[row].append(trackId);
        ++m_matchedCount;
    }
    m_mappingValid = true;
    m_mappingAge.start();
}

// ------------------------------------------------------------------ queries

QList<LyricsIndex::Hit> LyricsIndex::search(const QString& query) {
    QList<Hit> hits;
    const std::string folded = fold(query);
    if (folded.empty() || !ensureLoaded()) {
        return hits;
    }
    ensureLibraryMapping();
    for (int row = 0; row < static_cast<int>(m_songs.size()); ++row) {
        if (m_trackIdsByRow[row].isEmpty()) {
            continue;
        }
        const Song& song = m_songs[static_cast<size_t>(row)];
        QString line;
        const double score = scoreSong(song, folded, &line);
        if (score <= 0.0) {
            continue;
        }
        for (const TrackId& trackId : std::as_const(m_trackIdsByRow[row])) {
            hits.append(Hit{trackId, score, line, song.heard});
        }
    }
    std::stable_sort(hits.begin(), hits.end(), [](const Hit& lhs, const Hit& rhs) {
        return lhs.score > rhs.score;
    });
    // Everything at or above the threshold, at least minResults(), at most maxResults().
    const double threshold = minScore();
    int keep = 0;
    while (keep < hits.size() && hits.at(keep).score >= threshold) {
        ++keep;
    }
    keep = std::max(keep, std::min(minResults(), static_cast<int>(hits.size())));
    keep = std::min(keep, maxResults());
    hits.resize(keep);
    return hits;
}

LyricsIndex::Status LyricsIndex::status() {
    Status status;
    status.loaded = ensureLoaded();
    status.filePath = m_filePath;
    status.error = m_error;
    status.builtAt = m_builtAt;
    if (!status.loaded) {
        return status;
    }
    ensureLibraryMapping();
    status.songCount = static_cast<int>(m_songs.size());
    status.heardCount = static_cast<int>(std::count_if(m_songs.begin(),
            m_songs.end(),
            [](const Song& song) { return song.heard; }));
    status.libraryTrackCount = m_libraryTrackCount;
    status.matchedCount = m_matchedCount;
    return status;
}
