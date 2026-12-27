#include "library/stempairfollower.h"

#include <QFileInfo>
#include <QFutureWatcher>
#include <QSqlError>
#include <QSqlQuery>
#include <QThread>
#include <QTimer>
#include <QtConcurrentRun>
#include <algorithm>
#include <cmath>

#include "analyzer/analyzerthread.h"
#include "engine/engine.h"
#include "library/bargrid/bargridstore.h"
#include "library/bpmapproval/bpmapproval.h"
#include "library/stemaudioalign.h"
#include "library/stemoriginal.h"
#include "library/trackcollectionmanager.h"
#include "moc_stempairfollower.cpp"
#include "track/bargrid.h"
#include "track/keyutils.h"
#include "track/track.h"
#include "util/logger.h"

namespace mixxx::stempair {

namespace {

const mixxx::Logger kLogger("StemPairFollower");

Follower* s_pInstance = nullptr;

/// Grid nudges come in bursts (every click of "beats earlier" is one change);
/// the other half follows once Andy stopped for this long.
constexpr int kDebounceMillis = 1500;
/// B3: dragging a loop end or a cue fires many updates; share once he let go.
constexpr int kCueDebounceMillis = 600;

QString labelOf(const Track& track) {
    return track.getArtist().isEmpty()
            ? track.getTitle()
            : track.getArtist() + QStringLiteral(" - ") + track.getTitle();
}

} // namespace

bool ensureOffsetTable(const QSqlDatabase& db) {
    QSqlQuery query(db);
    if (!query.exec(QStringLiteral(
                "CREATE TABLE IF NOT EXISTS andy_stem_offset ("
                "stem_id INTEGER NOT NULL, "
                "original_id INTEGER NOT NULL, "
                "offset_s REAL NOT NULL, "
                "correlation REAL NOT NULL, "
                "measured_at TEXT NOT NULL, "
                "PRIMARY KEY (stem_id, original_id))"))) {
        kLogger.warning() << "could not create andy_stem_offset:" << query.lastError().text();
        return false;
    }
    return true;
}

std::optional<double> cachedOffset(const QSqlDatabase& db, TrackId stemId, TrackId originalId) {
    QSqlQuery query(db);
    query.prepare(QStringLiteral(
            "SELECT offset_s FROM andy_stem_offset WHERE stem_id = ? AND original_id = ?"));
    query.addBindValue(stemId.toVariant());
    query.addBindValue(originalId.toVariant());
    if (!query.exec() || !query.next()) {
        return std::nullopt;
    }
    return query.value(0).toDouble();
}

bool storeOffset(const QSqlDatabase& db,
        TrackId stemId,
        TrackId originalId,
        double seconds,
        double correlation) {
    QSqlQuery query(db);
    query.prepare(QStringLiteral(
            "INSERT OR REPLACE INTO andy_stem_offset "
            "(stem_id, original_id, offset_s, correlation, measured_at) "
            "VALUES (?, ?, ?, ?, ?)"));
    query.addBindValue(stemId.toVariant());
    query.addBindValue(originalId.toVariant());
    query.addBindValue(seconds);
    query.addBindValue(correlation);
    query.addBindValue(QDateTime::currentDateTime().toString(Qt::ISODate));
    if (!query.exec()) {
        kLogger.warning() << "could not store the stem offset:" << query.lastError().text();
        return false;
    }
    return true;
}

void forgetOffset(const QSqlDatabase& db, TrackId trackId) {
    if (!ensureOffsetTable(db)) {
        return;
    }
    QSqlQuery query(db);
    query.prepare(QStringLiteral(
            "DELETE FROM andy_stem_offset WHERE stem_id = ? OR original_id = ?"));
    query.addBindValue(trackId.toVariant());
    query.addBindValue(trackId.toVariant());
    if (!query.exec()) {
        kLogger.warning() << "could not forget the stem offset:" << query.lastError().text();
    }
}

namespace {

bool ensureCatchUpTable(const QSqlDatabase& db) {
    QSqlQuery query(db);
    if (!query.exec(QStringLiteral(
                "CREATE TABLE IF NOT EXISTS andy_stem_catch_up ("
                "original_id INTEGER PRIMARY KEY, "
                "grid INTEGER NOT NULL, "
                "key INTEGER NOT NULL, "
                "approve INTEGER NOT NULL, "
                "grid_approved INTEGER NOT NULL, "
                "beats_moved INTEGER NOT NULL, "
                "hotcues TEXT NOT NULL, "
                "analyzer_hotcues TEXT NOT NULL)"))) {
        kLogger.warning() << "could not create andy_stem_catch_up:" << query.lastError().text();
        return false;
    }
    return true;
}

QString slotsToText(const QList<int>& indices) {
    QStringList texts;
    for (int slot : indices) {
        texts.append(QString::number(slot));
    }
    // Not null, the column doesn't take that.
    return texts.isEmpty() ? QLatin1String("") : texts.join(QChar(','));
}

QList<int> slotsFromText(const QString& text) {
    QList<int> indices;
    const auto parts = text.split(QChar(','), Qt::SkipEmptyParts);
    for (const QString& part : parts) {
        indices.append(part.toInt());
    }
    return indices;
}

void addSlots(QList<int>* pTo, const QList<int>& indices) {
    for (int slot : indices) {
        if (!pTo->contains(slot)) {
            pTo->append(slot);
        }
    }
}

} // namespace

CatchUp loadCatchUp(const QSqlDatabase& db, TrackId originalId) {
    CatchUp catchUp;
    QSqlQuery query(db);
    query.prepare(QStringLiteral(
            "SELECT grid, key, approve, grid_approved, beats_moved, hotcues, analyzer_hotcues "
            "FROM andy_stem_catch_up WHERE original_id = ?"));
    query.addBindValue(originalId.toVariant());
    if (query.exec() && query.next()) {
        catchUp.grid = query.value(0).toBool();
        catchUp.key = query.value(1).toBool();
        catchUp.approve = query.value(2).toBool();
        catchUp.gridApproved = query.value(3).toBool();
        catchUp.beatsMoved = query.value(4).toBool();
        catchUp.hotcues = slotsFromText(query.value(5).toString());
        catchUp.analyzerHotcues = slotsFromText(query.value(6).toString());
    }
    return catchUp;
}

bool storeCatchUp(const QSqlDatabase& db, TrackId originalId, const CatchUp& catchUp) {
    QSqlQuery query(db);
    if (catchUp.isEmpty()) {
        query.prepare(QStringLiteral("DELETE FROM andy_stem_catch_up WHERE original_id = ?"));
        query.addBindValue(originalId.toVariant());
    } else {
        query.prepare(QStringLiteral(
                "INSERT OR REPLACE INTO andy_stem_catch_up (original_id, grid, key, approve, "
                "grid_approved, beats_moved, hotcues, analyzer_hotcues) "
                "VALUES (?, ?, ?, ?, ?, ?, ?, ?)"));
        query.addBindValue(originalId.toVariant());
        for (const bool flag : {catchUp.grid,
                     catchUp.key,
                     catchUp.approve,
                     catchUp.gridApproved,
                     catchUp.beatsMoved}) {
            query.addBindValue(flag ? 1 : 0);
        }
        query.addBindValue(slotsToText(catchUp.hotcues));
        query.addBindValue(slotsToText(catchUp.analyzerHotcues));
    }
    if (!query.exec()) {
        kLogger.warning() << "could not note what a stem misses:" << query.lastError().text();
        return false;
    }
    return true;
}

Snapshot snapshotOf(const Track& track) {
    return Snapshot{track.getBeats(), track.getKeys().getGlobalKey(), track.getBpm()};
}

bool isBeatShift(const Snapshot& before, const Track& now) {
    return bpmapproval::sameBpm(before.bpm, now.getBpm());
}

bool isOwnGridEdit(const Snapshot& before, const Track& now, bool fromAnalyzer) {
    if (fromAnalyzer || !before.pBeats) {
        return false; // analysis, or the track's very first grid
    }
    const BeatsPointer pNow = now.getBeats();
    return pNow && pNow != before.pBeats;
}

bool isOwnKeyEdit(const Snapshot& before, const Track& now, bool fromAnalyzer) {
    if (fromAnalyzer || before.key == track::io::key::INVALID) {
        return false;
    }
    const auto key = now.getKeys().getGlobalKey();
    return key != track::io::key::INVALID && key != before.key;
}

QList<Pair> loadPairs(const QSqlDatabase& db) {
    bpmapproval::ensureTable(db);
    QSqlQuery query(db);
    if (!query.exec(QStringLiteral(
                "SELECT library.id, track_locations.location, library.artist, "
                "library.title, library.bpm, library.key_id, "
                "andy_bpm_approved.bpm, andy_bpm_approved.approved, "
                "andy_bpm_approved.approved_at, library.duration "
                "FROM library JOIN track_locations "
                "ON library.location = track_locations.id "
                "LEFT JOIN andy_bpm_approved ON andy_bpm_approved.track_id = library.id "
                "WHERE library.mixxx_deleted = 0 AND track_locations.fs_deleted = 0"))) {
        kLogger.warning() << "could not read the library:" << query.lastError().text();
        return {};
    }
    QHash<TrackId, PairSide> sides;
    QList<TrackId> stems;
    QHash<TrackId, std::pair<QString, QString>> names;
    while (query.next()) {
        PairSide side;
        side.id = TrackId(query.value(0));
        side.location = query.value(1).toString();
        const QString artist = query.value(2).toString();
        const QString title = query.value(3).toString();
        side.label = artist.isEmpty() ? title : artist + QStringLiteral(" - ") + title;
        side.bpm = query.value(4).toDouble();
        side.key = static_cast<track::io::key::ChromaticKey>(query.value(5).toInt());
        side.approved = !query.value(6).isNull() && query.value(7).toInt() != 0 &&
                bpmapproval::sameBpm(query.value(6).toDouble(), side.bpm) && side.bpm > 0;
        side.approvedAt = QDateTime::fromString(query.value(8).toString(), Qt::ISODate);
        side.durationSeconds = query.value(9).toDouble();
        sides.insert(side.id, side);
        names.insert(side.id, {artist, title});
        if (stemoriginal::isStemFileLocation(side.location)) {
            stems.append(side.id);
        }
    }
    QList<Pair> pairs;
    for (const TrackId& stemId : std::as_const(stems)) {
        const PairSide& stem = sides[stemId];
        // The lookup only needs location, artist and title.
        const TrackPointer pProbe = Track::newTemporary(stem.location);
        pProbe->setArtist(names[stemId].first);
        pProbe->setTitle(names[stemId].second);
        const TrackId originalId = stemoriginal::findOriginalTrackId(db, *pProbe);
        if (originalId.isValid() && sides.contains(originalId)) {
            pairs.append(Pair{stem, sides[originalId]});
        }
    }
    return pairs;
}

QList<SyncStep> planSync(const QList<Pair>& pairs) {
    QList<SyncStep> steps;
    for (const Pair& pair : pairs) {
        const PairSide& s = pair.stem;
        const PairSide& o = pair.original;
        const bool bpmDiffers = (s.bpm > 0 || o.bpm > 0) && !bpmapproval::sameBpm(s.bpm, o.bpm);
        const bool keyDiffers = (s.key != track::io::key::INVALID ||
                                        o.key != track::io::key::INVALID) &&
                s.key != o.key;
        if (!bpmDiffers && !keyDiffers) {
            continue;
        }
        bool stemWins;
        if (s.approved != o.approved) {
            stemWins = s.approved;
        } else if (s.approved) {
            stemWins = s.approvedAt > o.approvedAt; // the newer approval
        } else {
            stemWins = false; // neither: the original
        }
        // A half without a BPM can't hand over a grid.
        if (bpmDiffers && (stemWins ? s.bpm : o.bpm) <= 0) {
            stemWins = !stemWins;
        }
        const PairSide& winner = stemWins ? s : o;
        const PairSide& loser = stemWins ? o : s;
        SyncStep step;
        step.winner = winner.id;
        step.winnerIsStem = stemWins;
        step.grid = bpmDiffers;
        step.key = keyDiffers && winner.key != track::io::key::INVALID;
        if (!step.grid && !step.key) {
            continue; // only the loser has a key - nothing to hand over
        }
        QStringList what;
        if (step.grid) {
            what << QStringLiteral("%1 -> %2 BPM")
                            .arg(loser.bpm, 0, 'f', 2)
                            .arg(winner.bpm, 0, 'f', 2);
        }
        if (step.key) {
            what << QStringLiteral("key %1 -> %2")
                            .arg(KeyUtils::keyToString(loser.key),
                                    KeyUtils::keyToString(winner.key));
        }
        step.line = QStringLiteral("%1: %2 %3 (%4)")
                            .arg(winner.label,
                                    stemWins ? QStringLiteral("original") : QStringLiteral("stem"),
                                    what.join(QStringLiteral(", ")),
                                    winner.approved ? QStringLiteral("approved on the %1")
                                                              .arg(stemWins ? QStringLiteral("stem")
                                                                            : QStringLiteral("original"))
                                                    : QStringLiteral("original wins"));
        steps.append(step);
    }
    std::sort(steps.begin(), steps.end(), [](const SyncStep& a, const SyncStep& b) {
        return a.line.compare(b.line, Qt::CaseInsensitive) < 0;
    });
    return steps;
}

std::optional<double> beatShiftSeconds(const Beats& original,
        const Beats& stem,
        double durationSeconds,
        double offsetSeconds) {
    std::vector<double> shifts;
    for (const double place : {0.1, 0.3, 0.5, 0.7, 0.9}) {
        const double at = place * durationSeconds;
        const auto apart = stemoriginal::beatGridTimeOffsetSeconds(original, stem, at);
        const double beat = stemoriginal::beatPeriodSecondsAt(original, at);
        if (apart && beat > 0) {
            // The closest beat once the audio delay is taken off.
            shifts.push_back(std::remainder(*apart - offsetSeconds, beat));
        }
    }
    if (shifts.empty()) {
        return std::nullopt;
    }
    const auto middle = shifts.begin() + shifts.size() / 2;
    std::nth_element(shifts.begin(), middle, shifts.end());
    return *middle;
}

QString shiftLine(const ShiftedPair& shifted) {
    const int millis = qRound(std::abs(shifted.seconds) * 1000);
    const QString text = QStringLiteral("%1: %2 BPM on both, ")
                           .arg(shifted.pair.original.label)
                           .arg(shifted.pair.original.bpm, 0, 'f', 2);
    if (shifted.atLeast) {
        // Which way isn't certain without the audio delay.
        return text + QStringLiteral("beats at least %1 ms apart").arg(millis);
    }
    return text +
            QStringLiteral("the stem's beats are %1 ms %2")
                    .arg(millis)
                    .arg(shifted.seconds < 0 ? QStringLiteral("early") : QStringLiteral("late"));
}

std::optional<SyncStep> planShift(
        const ShiftedPair& shifted, bool stemGridApproved, bool originalGridApproved) {
    if (stemGridApproved == originalGridApproved) {
        return std::nullopt;
    }
    SyncStep step;
    step.winner = stemGridApproved ? shifted.pair.stem.id : shifted.pair.original.id;
    step.winnerIsStem = stemGridApproved;
    step.grid = true;
    step.gridApproved = true;
    step.line = QStringLiteral("%1 (grid approved on the %2, the %3 gets its beats)")
                        .arg(shiftLine(shifted),
                                stemGridApproved ? QStringLiteral("stem")
                                                 : QStringLiteral("original"),
                                stemGridApproved ? QStringLiteral("original")
                                                 : QStringLiteral("stem"));
    return step;
}

QList<ShiftedPair> findShiftedPairs(const QSqlDatabase& db,
        const QList<Pair>& pairs,
        const std::function<std::optional<double>(const Pair&)>& measure) {
    QSqlQuery query(db);
    query.prepare(QStringLiteral(
            "SELECT samplerate, beats_version, beats_sub_version, beats "
            "FROM library WHERE id = ?"));
    const auto beatsOf = [&query](TrackId id) -> BeatsPointer {
        query.bindValue(0, id.toVariant());
        if (!query.exec() || !query.next()) {
            return nullptr;
        }
        const audio::SampleRate rate(query.value(0).toUInt());
        const QByteArray blob = query.value(3).toByteArray();
        if (!rate.isValid() || blob.isEmpty()) {
            return nullptr;
        }
        return Beats::fromByteArray(
                rate, query.value(1).toString(), query.value(2).toString(), blob);
    };
    constexpr double kMinDelay = stemoriginal::kMinPlausibleShiftMillis / 1000.0;
    constexpr double kMaxDelay = stemoriginal::kMaxPlausibleShiftMillis / 1000.0;
    QList<ShiftedPair> shifted;
    for (const Pair& pair : pairs) {
        if (pair.stem.bpm <= 0 || !bpmapproval::sameBpm(pair.stem.bpm, pair.original.bpm)) {
            continue; // planSync() has it
        }
        const BeatsPointer pOriginal = beatsOf(pair.original.id);
        const BeatsPointer pStem = beatsOf(pair.stem.id);
        if (!pOriginal || !pStem) {
            continue;
        }
        const auto shiftAt = [&](double offset) {
            return beatShiftSeconds(
                    *pOriginal, *pStem, pair.original.durationSeconds, offset);
        };
        ShiftedPair found{pair};
        auto offset = cachedOffset(db, pair.stem.id, pair.original.id);
        if (!offset) {
            // Every audio delay is between the two: are the beats apart by one?
            const auto early = shiftAt(kMinDelay);
            const auto late = shiftAt(kMaxDelay);
            if (!early || !late || (*early >= 0 && *late <= 0)) {
                continue;
            }
            offset = measure(pair);
            if (!offset) {
                found.seconds = std::abs(*early) < std::abs(*late) ? *early : *late;
                found.atLeast = true;
            }
        }
        if (offset) {
            const auto shift = shiftAt(*offset);
            if (!shift) {
                continue;
            }
            found.seconds = *shift;
        }
        if (std::abs(found.seconds) > kBeatShiftToleranceSeconds) {
            shifted.append(found);
        }
    }
    std::sort(shifted.begin(), shifted.end(), [](const ShiftedPair& a, const ShiftedPair& b) {
        return a.pair.original.label.compare(b.pair.original.label, Qt::CaseInsensitive) < 0;
    });
    return shifted;
}

QString slotText(int slot, const stemoriginal::HotcueSlot& cue) {
    const auto minSec = [](double seconds) {
        const int whole = static_cast<int>(seconds);
        return QStringLiteral("%1:%2.%3")
                .arg(whole / 60)
                .arg(whole % 60, 2, 10, QLatin1Char('0'))
                .arg(static_cast<int>((seconds - whole) * 1000), 3, 10, QLatin1Char('0'));
    };
    QString text = QStringLiteral("hotcue %1 at %2").arg(slot + 1).arg(minSec(cue.startSeconds));
    if (cue.type == CueType::Loop && cue.endSeconds >= 0) {
        text += QStringLiteral(" loop %1 s").arg(cue.endSeconds - cue.startSeconds, 0, 'f', 2);
    }
    text += QStringLiteral(" colour #%1").arg(
            QString::number(static_cast<quint32>(cue.color), 16)
                    .rightJustified(6, QLatin1Char('0'))
                    .toUpper());
    if (!cue.label.isEmpty()) {
        text += QStringLiteral(" \"%1\"").arg(cue.label);
    }
    return text;
}

namespace {

/// His "checked" cues (Andy 2026-12-07): anything but the orange default, a
/// white loop (= loop not checked yet) and the A4 unchecked ◌.
bool isCheckedCue(const stemoriginal::HotcueSlot& cue) {
    return cue.color != RgbColor(0xFF8000) && cue.color != RgbColor(0xF2F2FF) &&
            !cue.label.startsWith(bargrid::kUncheckedMark);
}

} // namespace

std::optional<HotcueLink> planHotcueLink(const stemoriginal::HotcueBank& original,
        const stemoriginal::HotcueBank& stem) {
    HotcueLink link;
    for (int i = 0; i < stemoriginal::kSharedHotcueCount; ++i) {
        const auto& o = original[i];
        const auto& s = stem[i];
        if (!o.used && !s.used) {
            continue;
        }
        if (!o.used) {
            link.toOriginal.append(i); // empty on the original: the stem's fills it
            continue;
        }
        if (!s.used) {
            link.toStem.append(i);
            continue;
        }
        if (stemoriginal::sameHotcue(o, s, 0.0, kLinkToleranceSeconds)) {
            continue; // same cue, only the codec delay apart
        }
        link.toStem.append(i); // original wins
        link.lost.append({i, s});
        link.conflict = link.conflict || isCheckedCue(s);
    }
    if (link.toStem.isEmpty() && link.toOriginal.isEmpty()) {
        return std::nullopt;
    }
    return link;
}

bool wouldLoseCue(const stemoriginal::HotcueBank& target,
        const stemoriginal::HotcueBank& source,
        const QList<int>& indices,
        double offsetSeconds) {
    stemoriginal::HotcueBank after = target;
    for (int i : indices) {
        after[i] = source[i];
        after[i].startSeconds += offsetSeconds;
        if (after[i].endSeconds >= 0) {
            after[i].endSeconds += offsetSeconds;
        }
    }
    return std::any_of(indices.cbegin(), indices.cend(), [&](int i) {
        return target[i].used &&
                std::none_of(after.cbegin(), after.cend(), [&](const auto& slot) {
                    return stemoriginal::sameHotcue(
                            slot, target[i], 0.0, kLinkToleranceSeconds);
                });
    });
}

QHash<TrackId, stemoriginal::HotcueBank> loadHotcueBanks(const QSqlDatabase& db) {
    QHash<TrackId, stemoriginal::HotcueBank> banks;
    QSqlQuery query(db);
    if (!query.exec(QStringLiteral(
                "SELECT cues.track_id, cues.type, cues.position, cues.length, cues.hotcue, "
                "cues.label, cues.color, library.samplerate FROM cues "
                "JOIN library ON library.id = cues.track_id "
                "WHERE cues.hotcue >= %1 AND cues.hotcue < %2")
                        .arg(kFirstHotCueIndex)
                        .arg(kFirstHotCueIndex + stemoriginal::kSharedHotcueCount))) {
        kLogger.warning() << "could not read the cues:" << query.lastError().text();
        return banks;
    }
    while (query.next()) {
        const double rate = query.value(7).toDouble();
        if (rate <= 0) {
            continue;
        }
        // Stored in engine samples (2 per frame), like CueDAO reads them.
        const double samplesPerSecond = rate * kEngineChannelOutputCount;
        stemoriginal::HotcueSlot slot;
        slot.used = true;
        slot.type = static_cast<CueType>(query.value(1).toInt());
        slot.startSeconds = query.value(2).toDouble() / samplesPerSecond;
        const double length = query.value(3).toDouble();
        slot.endSeconds = slot.type == CueType::Loop && length > 0
                ? slot.startSeconds + length / samplesPerSecond
                : -1.0;
        slot.color = RgbColor(static_cast<RgbColor::code_t>(query.value(6).toUInt()));
        slot.label = query.value(5).toString();
        banks[TrackId(query.value(0))][query.value(4).toInt() - kFirstHotCueIndex] = slot;
    }
    return banks;
}

QList<HotcueLink> planHotcueLinks(const QList<Pair>& pairs,
        const QHash<TrackId, stemoriginal::HotcueBank>& banks) {
    QList<HotcueLink> links;
    for (const Pair& pair : pairs) {
        auto link = planHotcueLink(banks.value(pair.original.id), banks.value(pair.stem.id));
        if (!link) {
            continue;
        }
        link->stem = pair.stem.id;
        link->original = pair.original.id;
        link->label = pair.original.label;
        QStringList parts;
        if (!link->toStem.isEmpty()) {
            parts << QStringLiteral("stem gets %1 from the original")
                             .arg(link->toStem.size());
        }
        if (!link->toOriginal.isEmpty()) {
            parts << QStringLiteral("original gets %1 from the stem")
                             .arg(link->toOriginal.size());
        }
        if (!link->lost.isEmpty()) {
            parts << QStringLiteral("%1 stem cue(s) replaced%2")
                             .arg(link->lost.size())
                             .arg(link->conflict ? QStringLiteral(" - CONFLICT") : QString());
        }
        link->line = QStringLiteral("%1: %2").arg(link->label, parts.join(QStringLiteral(", ")));
        links.append(*link);
    }
    std::sort(links.begin(), links.end(), [](const HotcueLink& a, const HotcueLink& b) {
        if (a.conflict != b.conflict) {
            return a.conflict; // conflicts first
        }
        return a.label.compare(b.label, Qt::CaseInsensitive) < 0;
    });
    return links;
}

QString hotcueLinkReport(const QList<HotcueLink>& links) {
    QStringList out;
    out << QStringLiteral("Stem hotcues replaced by the original's (B3 first link, %1)")
                    .arg(QDateTime::currentDateTime().toString(Qt::ISODate));
    out << QStringLiteral("Positions are the STEM file's. CONFLICT = a checked cue "
                          "(not orange, not unchecked).");
    for (const auto& link : links) {
        if (link.lost.isEmpty()) {
            continue;
        }
        out << QString();
        out << QStringLiteral("%1%2").arg(link.label,
                       link.conflict ? QStringLiteral("  [CONFLICT]") : QString());
        for (const auto& [slot, cue] : link.lost) {
            out << QStringLiteral("  ") + slotText(slot, cue);
        }
    }
    return out.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

Follower::Follower(const QSqlDatabase& db,
        TrackCollectionManager* pTrackCollectionManager,
        QObject* pParent)
        : QObject(pParent),
          m_db(db),
          m_pTrackCollectionManager(pTrackCollectionManager),
          m_pDebounce(new QTimer(this)),
          m_pCueDebounce(new QTimer(this)) {
    ensureOffsetTable(m_db);
    ensureCatchUpTable(m_db);
    m_pDebounce->setSingleShot(true);
    m_pDebounce->setInterval(kDebounceMillis);
    connect(m_pDebounce, &QTimer::timeout, this, &Follower::flushPending);
    m_pCueDebounce->setSingleShot(true);
    m_pCueDebounce->setInterval(kCueDebounceMillis);
    connect(m_pCueDebounce, &QTimer::timeout, this, &Follower::flushPendingCues);
    s_pInstance = this;
}

Follower::~Follower() {
    if (s_pInstance == this) {
        s_pInstance = nullptr;
    }
}

Follower* Follower::instance() {
    return s_pInstance;
}

void Follower::watchDeck(const QString& group, const TrackPointer& pTrack) {
    auto it = m_decks.find(group);
    if (it != m_decks.end()) {
        disconnect(it->beats);
        disconnect(it->key);
        disconnect(it->cuesConnection);
        m_decks.erase(it);
    }
    if (!pTrack || !pTrack->getId().isValid()) {
        return;
    }
    const TrackId id = pTrack->getId();
    // The signal comes from whichever thread changed the track. Only that moment
    // tells an analyzer result apart from Andy's edit, so look at the thread
    // right there and do the rest on the main thread.
    auto handler = [this, id]() {
        const bool fromAnalyzer =
                dynamic_cast<AnalyzerThread*>(QThread::currentThread()) != nullptr;
        QMetaObject::invokeMethod(
                this,
                [this, id, fromAnalyzer]() { onChanged(id, fromAnalyzer); },
                Qt::QueuedConnection);
    };
    Watched watched;
    watched.pTrack = pTrack;
    watched.snapshot = snapshotOf(*pTrack);
    watched.beats = connect(pTrack.get(), &Track::beatsUpdated, this, handler, Qt::DirectConnection);
    watched.key = connect(pTrack.get(), &Track::keyChanged, this, handler, Qt::DirectConnection);
    // B3 + N2: hotcues 1-16. The engine changes cues from its own thread too.
    watched.cues = stemoriginal::hotcueBankOf(*pTrack);
    watched.cuesConnection = connect(
            pTrack.get(),
            &Track::cuesUpdated,
            this,
            [this, id, pSender = pTrack.get()]() {
                std::optional<stemoriginal::HotcueBank> analysed;
                if (dynamic_cast<AnalyzerThread*>(QThread::currentThread())) {
                    analysed = stemoriginal::hotcueBankOf(*pSender);
                }
                QMetaObject::invokeMethod(
                        this,
                        [this, id, analysed]() { onCuesChanged(id, analysed); },
                        Qt::QueuedConnection);
            },
            Qt::DirectConnection);
    m_decks.insert(group, watched);
}

void Follower::onChanged(TrackId id, bool fromAnalyzer) {
    for (auto it = m_decks.begin(); it != m_decks.end(); ++it) {
        if (!it->pTrack || it->pTrack->getId() != id) {
            continue;
        }
        const Snapshot before = it->snapshot;
        it->snapshot = snapshotOf(*it->pTrack);
        // Our own copy arriving is no edit: apply() already took the new snapshot.
        const bool grid = isOwnGridEdit(before, *it->pTrack, fromAnalyzer);
        const bool key = isOwnKeyEdit(before, *it->pTrack, fromAnalyzer);
        if (grid || key) {
            schedule(it->pTrack, before, grid, key);
        }
        return; // the same track on two decks is one track
    }
}

void Follower::userEdited(const TrackPointer& pTrack, const Snapshot& before) {
    if (!pTrack) {
        return;
    }
    const bool grid = isOwnGridEdit(before, *pTrack, false);
    const bool key = isOwnKeyEdit(before, *pTrack, false);
    if (grid || key) {
        schedule(pTrack, before, grid, key);
    }
    // A deck holding it sees the same change - keep its snapshot current so it
    // isn't scheduled twice.
    for (auto& watched : m_decks) {
        if (watched.pTrack == pTrack) {
            watched.snapshot = snapshotOf(*pTrack);
        }
    }
}

void Follower::schedule(
        const TrackPointer& pTrack, const Snapshot& before, bool grid, bool key) {
    const bool beatsMoved = grid && isBeatShift(before, *pTrack);
    auto it = m_pending.find(pTrack->getId());
    if (it == m_pending.end()) {
        m_pending.insert(
                pTrack->getId(), Pending{pTrack, before.pBeats, grid, key, beatsMoved});
    } else {
        // Keep the grid from before the whole burst: that's the one that still
        // lines up with the other half.
        it->grid = it->grid || grid;
        it->key = it->key || key;
        it->beatsMoved = it->beatsMoved || beatsMoved;
        if (!it->pBeforeEdit) {
            it->pBeforeEdit = before.pBeats;
        }
    }
    m_pDebounce->start();
}

void Follower::flushPending() {
    const auto pending = std::exchange(m_pending, {});
    for (const auto& p : pending) {
        follow(p.pTrack, p.grid, p.key, true, false, p.pBeforeEdit, true, !p.beatsMoved);
    }
}

void Follower::followApproval(const TrackPointerList& tracks, bool gridApproved) {
    for (const auto& pTrack : tracks) {
        if (!pTrack || !pTrack->getBeats()) {
            continue;
        }
        // Approving the grid says "these beats are right" - the other half gets
        // them. A plain BPM approval only copies when the number differs (CP225).
        follow(pTrack,
                true,
                false,
                true,
                gridApproved,
                pTrack->getBeats(),
                true,
                !gridApproved);
    }
}

void Follower::follow(const TrackPointer& pSource,
        bool grid,
        bool key,
        bool approve,
        bool gridApproved,
        BeatsPointer pBeforeEdit,
        bool async,
        bool keepMatchingBeats) {
    if (!pSource || !m_pTrackCollectionManager || (!grid && !key)) {
        return;
    }
    CatchUp what;
    what.grid = grid;
    what.key = key;
    what.approve = approve;
    what.gridApproved = gridApproved;
    what.beatsMoved = !keepMatchingBeats;
    const TrackPointer pTarget = counterpartOf(pSource);
    if (!pTarget) {
        rememberForLater(pSource, what);
        return; // no other half within reach
    }
    if (stemoriginal::isStemFileLocation(pSource->getLocation())) {
        dropFromCatchUp(pTarget->getId(), grid, key, {});
    }
    followOnto(pSource,
            pTarget,
            what,
            [this, pSource, pTarget, pBeforeEdit, async](const ThenWithOffset& then) {
                withOffset(pSource, pTarget, pBeforeEdit, async, then);
            });
}

void Follower::followOnto(const TrackPointer& pSource,
        const TrackPointer& pTarget,
        const CatchUp& what,
        const std::function<void(const ThenWithOffset&)>& lineUp) {
    const bool sourceIsStem = stemoriginal::isStemFileLocation(pSource->getLocation());
    bool grid = what.grid;
    const bool key = what.key;
    const bool approve = what.approve;
    const bool gridApproved = what.gridApproved;
    if (grid && !what.beatsMoved && pTarget->getBeats() && pTarget->getBpm() > 0 &&
            bpmapproval::sameBpm(pSource->getBpm(), pTarget->getBpm())) {
        if (approve) {
            approveBoth(pSource, pTarget);
        }
        grid = false;
        if (!key) {
            return;
        }
    }
    if (!grid) {
        apply(pSource, pTarget, false, key, false, false, std::nullopt);
        return;
    }
    lineUp([this, pSource, pTarget, key, approve, gridApproved, sourceIsStem](
                   std::optional<double> offset) {
        if (!offset) {
            say(tr("%1 couldn't be lined up - grid NOT copied, use Import From "
                   "Original Track - %2")
                            .arg(sourceIsStem ? tr("Original") : tr("Stem"),
                                    labelOf(*pSource)));
        }
        apply(pSource, pTarget, offset.has_value(), key, approve, gridApproved, offset);
    });
}

void Follower::say(const QString& text) {
    if (!m_isQuiet) {
        emit notice(text);
    }
}

void Follower::withOffset(const TrackPointer& pSource,
        const TrackPointer& pTarget,
        BeatsPointer pSourceGrid,
        bool async,
        const ThenWithOffset& then) {
    const bool sourceIsStem = stemoriginal::isStemFileLocation(pSource->getLocation());
    const TrackPointer pStem = sourceIsStem ? pSource : pTarget;
    const TrackPointer pOriginal = sourceIsStem ? pTarget : pSource;
    if (const auto cached = cachedOffset(m_db, pStem->getId(), pOriginal->getId())) {
        then(directedOffset(*cached, sourceIsStem));
        return;
    }
    // Not measured yet: decode both files (a second or two) and cross-correlate.
    auto finish = [this, pSource, pTarget, pStem, pOriginal, sourceIsStem, pSourceGrid, then](
                          std::optional<stemaudioalign::AudioOffset> measured) {
        std::optional<double> offset;
        if (measured) {
            storeOffset(m_db,
                    pStem->getId(),
                    pOriginal->getId(),
                    measured->seconds,
                    measured->correlation);
            offset = directedOffset(measured->seconds, sourceIsStem);
        } else if (const BeatsPointer pTargetBeats = pTarget->getBeats();
                pSourceGrid && pTargetBeats) {
            // The audio didn't match well enough: fall back on how the two grids
            // sit against each other (before Andy's edit, for a grid edit).
            const double anchor = std::max(0.0, pSource->getDuration() / 2.0);
            if (stemoriginal::tempoIsCompatible(*pSourceGrid, *pTargetBeats, anchor)) {
                offset = stemoriginal::beatGridTimeOffsetSeconds(
                        *pSourceGrid, *pTargetBeats, anchor);
            }
        }
        if (!offset) {
            kLogger.warning() << "could not line up" << pSource->getLocation()
                              << "with" << pTarget->getLocation();
        }
        then(offset);
    };
    if (!async) {
        finish(stemaudioalign::measureTrackOffset(pOriginal, pStem));
        return;
    }
    auto* pWatcher = new QFutureWatcher<std::optional<stemaudioalign::AudioOffset>>(this);
    connect(pWatcher,
            &QFutureWatcher<std::optional<stemaudioalign::AudioOffset>>::finished,
            this,
            [pWatcher, finish]() {
                finish(pWatcher->result());
                pWatcher->deleteLater();
            });
    pWatcher->setFuture(QtConcurrent::run([pOriginal, pStem]() {
        return stemaudioalign::measureTrackOffset(pOriginal, pStem);
    }));
}

std::optional<double> Follower::measurePair(const Pair& pair) {
    if (!m_pTrackCollectionManager) {
        return std::nullopt;
    }
    const TrackPointer pOriginal = m_pTrackCollectionManager->getTrackById(pair.original.id);
    const TrackPointer pStem = m_pTrackCollectionManager->getTrackById(pair.stem.id);
    if (!pOriginal || !pStem) {
        return std::nullopt;
    }
    std::optional<double> stemLater;
    withOffset(pOriginal, pStem, nullptr, false, [&stemLater](std::optional<double> offset) {
        stemLater = offset;
    });
    return stemLater;
}

TrackPointer Follower::counterpartOf(const TrackPointer& pSource) const {
    if (!pSource || !m_pTrackCollectionManager) {
        return nullptr;
    }
    const bool sourceIsStem = stemoriginal::isStemFileLocation(pSource->getLocation());
    const TrackId targetId = stemoriginal::findCounterpartTrackId(m_db,
            *pSource,
            sourceIsStem ? stemoriginal::Counterpart::Original
                         : stemoriginal::Counterpart::Stem);
    if (!targetId.isValid()) {
        return nullptr;
    }
    return m_pTrackCollectionManager->getTrackById(targetId);
}

void Follower::onCuesChanged(
        TrackId id, const std::optional<stemoriginal::HotcueBank>& analysed) {
    for (auto it = m_decks.begin(); it != m_decks.end(); ++it) {
        if (!it->pTrack || it->pTrack->getId() != id) {
            continue;
        }
        const stemoriginal::HotcueBank before = it->cues;
        it->cues = analysed ? *analysed : stemoriginal::hotcueBankOf(*it->pTrack);
        // CP217: compared slot by slot, never by time - an edit he makes on this half
        // right after a copy arrived here has to reach the other half too.
        const QList<int> indices = stemoriginal::changedHotcueSlots(before, it->cues);
        if (indices.isEmpty()) {
            return; // our own copy arriving: applyHotcues() already noted it
        }
        PendingCues& pending = m_pendingCues[id];
        pending.pTrack = it->pTrack;
        for (int slot : indices) {
            // The label of a cue the analysis just made arrives on this thread
            // (cues live here), so a slot it wrote stays its until the burst ends.
            const bool byAnalysis = analysed || pending.analyzerIndices.contains(slot);
            QList<int>& pendingSlots =
                    byAnalysis ? pending.analyzerIndices : pending.indices;
            if (!pendingSlots.contains(slot)) {
                pendingSlots.append(slot);
            }
        }
        m_pCueDebounce->start();
        return; // the same track on two decks is one track
    }
}

void Follower::flushPendingCues() {
    const auto pending = std::exchange(m_pendingCues, {});
    QList<int> analyzerOnly;
    for (const auto& p : pending) {
        shareHotcues(p.pTrack, p.indices, true);
        // CP216: a slot he touched himself in the same burst is his edit.
        analyzerOnly.clear();
        for (int slot : p.analyzerIndices) {
            if (!p.indices.contains(slot)) {
                analyzerOnly.append(slot);
            }
        }
        shareHotcues(p.pTrack, analyzerOnly, true, true);
    }
}

bool Follower::applyHotcueLink(const HotcueLink& link) {
    if (!m_pTrackCollectionManager) {
        return false;
    }
    const TrackPointer pOriginal = m_pTrackCollectionManager->getTrackById(link.original);
    const TrackPointer pStem = m_pTrackCollectionManager->getTrackById(link.stem);
    if (!pOriginal || !pStem) {
        return false;
    }
    bool ok = false;
    withOffset(pOriginal,
            pStem,
            pOriginal->getBeats(),
            false,
            [&](std::optional<double> offset) {
                if (!offset) {
                    return;
                }
                if (!link.toStem.isEmpty()) {
                    applyHotcues(pOriginal, pStem, link.toStem, *offset);
                }
                if (!link.toOriginal.isEmpty()) {
                    applyHotcues(pStem, pOriginal, link.toOriginal, -*offset);
                }
                ok = true;
            });
    return ok;
}

void Follower::shareHotcues(const TrackPointer& pSource,
        const QList<int>& indices,
        bool async,
        bool fromAnalyzer,
        bool quiet) {
    if (!pSource || indices.isEmpty()) {
        return;
    }
    const TrackPointer pTarget = counterpartOf(pSource);
    if (!pTarget) {
        CatchUp what;
        (fromAnalyzer ? what.analyzerHotcues : what.hotcues) = indices;
        rememberForLater(pSource, what);
        return;
    }
    if (!fromAnalyzer && stemoriginal::isStemFileLocation(pSource->getLocation())) {
        dropFromCatchUp(pTarget->getId(), false, false, indices);
    }
    withOffset(pSource,
            pTarget,
            pSource->getBeats(),
            async,
            [this, pSource, pTarget, indices, fromAnalyzer, quiet](std::optional<double> offset) {
                shareOnto(pSource, pTarget, indices, offset, fromAnalyzer, quiet);
            });
}

void Follower::shareOnto(const TrackPointer& pSource,
        const TrackPointer& pTarget,
        const QList<int>& indices,
        std::optional<double> offset,
        bool fromAnalyzer,
        bool quiet) {
    if (!offset) {
        say(tr("%1 couldn't be lined up - hotcue NOT shared - %2")
                        .arg(stemoriginal::isStemFileLocation(pSource->getLocation())
                                        ? tr("Original")
                                        : tr("Stem"),
                                labelOf(*pSource)));
        return;
    }
    // CP216: a start marker set by an analysis never replaces a cue
    // that only the other half has.
    if (fromAnalyzer &&
            wouldLoseCue(stemoriginal::hotcueBankOf(*pTarget),
                    stemoriginal::hotcueBankOf(*pSource),
                    indices,
                    *offset)) {
        kLogger.info() << "analysis changed hotcues of" << pSource->getLocation()
                       << "- not shared, would replace cues of" << pTarget->getLocation();
        return;
    }
    applyHotcues(pSource, pTarget, indices, *offset, quiet);
}

void Follower::rememberForLater(const TrackPointer& pSource, const CatchUp& what) {
    if (stemoriginal::isStemFileLocation(pSource->getLocation()) ||
            !stemoriginal::findStemOnAbsentDrive(m_db, *pSource).isValid()) {
        return;
    }
    CatchUp all = loadCatchUp(m_db, pSource->getId());
    all.grid = all.grid || what.grid;
    all.key = all.key || what.key;
    if (what.grid) { // these belong to the grid
        all.approve = all.approve || what.approve;
        all.gridApproved = all.gridApproved || what.gridApproved;
        all.beatsMoved = all.beatsMoved || what.beatsMoved;
    }
    addSlots(&all.hotcues, what.hotcues);
    addSlots(&all.analyzerHotcues, what.analyzerHotcues);
    storeCatchUp(m_db, pSource->getId(), all);
    kLogger.info() << "the stem is on the external drive, it gets the change later:"
                   << pSource->getLocation();
}

void Follower::dropFromCatchUp(
        TrackId originalId, bool grid, bool key, const QList<int>& hotcues) {
    CatchUp left = loadCatchUp(m_db, originalId);
    if (left.isEmpty()) {
        return;
    }
    if (grid) {
        left.grid = false;
        left.approve = false;
        left.gridApproved = false;
        left.beatsMoved = false;
    }
    left.key = left.key && !key;
    for (int slot : hotcues) {
        left.hotcues.removeAll(slot);
        left.analyzerHotcues.removeAll(slot);
    }
    storeCatchUp(m_db, originalId, left);
}

void Follower::catchUp() {
    QSqlQuery query(m_db);
    if (!query.exec(QStringLiteral("SELECT original_id FROM andy_stem_catch_up"))) {
        return;
    }
    while (query.next()) {
        const TrackId id(query.value(0));
        if (!m_catchUpQueue.contains(id)) {
            m_catchUpQueue.append(id);
        }
    }
    if (!m_isCatchingUp) {
        catchUpNext();
    }
}

void Follower::catchUpNext() {
    m_isCatchingUp = false;
    while (!m_catchUpQueue.isEmpty() && m_pTrackCollectionManager) {
        const TrackId originalId = m_catchUpQueue.takeFirst();
        const TrackPointer pOriginal = m_pTrackCollectionManager->getTrackById(originalId);
        if (!pOriginal) { // not in the library any more
            storeCatchUp(m_db, originalId, CatchUp());
            continue;
        }
        const TrackPointer pStem = counterpartOf(pOriginal);
        const CatchUp planned = loadCatchUp(m_db, originalId);
        if (!pStem || planned.isEmpty()) {
            continue; // the drive is still away
        }
        m_isCatchingUp = true;
        // The original's beats have moved since the two lined up: no help then.
        withOffset(pOriginal,
                pStem,
                planned.grid ? nullptr : pOriginal->getBeats(),
                true,
                [this, originalId, pOriginal, pStem](std::optional<double> offset) {
                    // Read again: he may have edited the stem while the audio was compared.
                    const CatchUp what = loadCatchUp(m_db, originalId);
                    // Without the file the offset is only a guess from the beats.
                    if (!cachedOffset(m_db, pStem->getId(), originalId) &&
                            !QFileInfo::exists(pStem->getLocation())) {
                        kLogger.info() << "unplugged again, later:" << pStem->getLocation();
                    } else if (!what.isEmpty()) {
                        m_isQuiet = true;
                        if (what.grid || what.key) {
                            followOnto(pOriginal, pStem, what, [&offset](const auto& then) {
                                then(offset);
                            });
                        }
                        if (!what.hotcues.isEmpty()) {
                            shareOnto(pOriginal, pStem, what.hotcues, offset, false, true);
                        }
                        QList<int> byAnalysis = what.analyzerHotcues;
                        for (int slot : what.hotcues) {
                            byAnalysis.removeAll(slot);
                        }
                        if (!byAnalysis.isEmpty()) {
                            shareOnto(pOriginal, pStem, byAnalysis, offset, true, true);
                        }
                        m_isQuiet = false;
                        storeCatchUp(m_db, originalId, CatchUp());
                        ++(offset ? m_numCaughtUp : m_numNotLinedUp);
                    }
                    QTimer::singleShot(0, this, &Follower::catchUpNext);
                });
        return;
    }
    if (m_numCaughtUp > 0) {
        emit notice(tr("%n stem(s) on the external drive caught up with the original",
                "",
                m_numCaughtUp));
    }
    if (m_numNotLinedUp > 0) {
        emit notice(tr("%n stem(s) on the external drive couldn't be lined up, use Import "
                       "From Original Track (which ones: mixxx.log)",
                "",
                m_numNotLinedUp));
    }
    m_numCaughtUp = 0;
    m_numNotLinedUp = 0;
}

void Follower::applyHotcues(const TrackPointer& pSource,
        const TrackPointer& pTarget,
        const QList<int>& indices,
        double offset,
        bool quiet) {
    QStringList changed;
    emit cuesAboutToArrive(pTarget);
    for (int slot : indices) {
        if (stemoriginal::copyHotcueSlotToCounterpart(*pTarget, *pSource, slot, offset)) {
            changed << QString::number(slot + 1);
        }
    }
    emit cuesArrived(pTarget);
    for (auto& watched : m_decks) {
        if (watched.pTrack == pTarget) {
            watched.cues = stemoriginal::hotcueBankOf(*pTarget);
        }
    }
    if (changed.isEmpty()) {
        return;
    }
    kLogger.info() << "hotcues" << changed << "shared" << pSource->getLocation() << "->"
                   << pTarget->getLocation();
    if (quiet) {
        return;
    }
    emit notice(tr("%1 follows: hotcue %2 - %3")
                        .arg(stemoriginal::isStemFileLocation(pTarget->getLocation())
                                        ? tr("Stem")
                                        : tr("Original"),
                                changed.join(QStringLiteral(", ")),
                                labelOf(*pTarget)));
}

void Follower::approveBoth(const TrackPointer& pSource, const TrackPointer& pTarget) {
    // Andy's edit / approval = his BPM, on both halves (Ctrl+B pushes both as high).
    auto* pStore = bpmapproval::Store::instance();
    if (!pStore) {
        return;
    }
    QHash<TrackId, double> bpms;
    for (const auto& pTrack : {pSource, pTarget}) {
        if (pTrack->getBpm() > 0) {
            bpms.insert(pTrack->getId(), pTrack->getBpm());
        }
    }
    pStore->setApproved(bpms, true);
}

void Follower::apply(const TrackPointer& pSource,
        const TrackPointer& pTarget,
        bool grid,
        bool key,
        bool approve,
        bool gridApproved,
        std::optional<double> offset) {
    bool beatsCopied = false;
    bool keyCopied = false;
    if (grid && offset) {
        const auto result = stemoriginal::copyGridToCounterpart(*pTarget, *pSource, *offset, key);
        beatsCopied = result.beatsCopied;
        keyCopied = result.keyCopied;
    } else if (key) {
        keyCopied = stemoriginal::copyKeyToCounterpart(*pTarget, *pSource);
    }
    // Snapshots of decks holding the target: the copy is the new "before".
    for (auto& watched : m_decks) {
        if (watched.pTrack == pTarget) {
            watched.snapshot = snapshotOf(*pTarget);
        }
    }
    if (grid && offset && approve) {
        approveBoth(pSource, pTarget);
        if (gridApproved) {
            bargrid::setGridApproved(pTarget, true);
        }
    }
    if (!beatsCopied && !keyCopied) {
        return;
    }
    const bool targetIsStem = stemoriginal::isStemFileLocation(pTarget->getLocation());
    QStringList what;
    if (beatsCopied) {
        what << tr("%1 BPM").arg(pTarget->getBpm(), 0, 'f', 2);
    }
    if (keyCopied) {
        what << tr("key %1").arg(pTarget->getKeyText());
    }
    kLogger.info() << "followed" << pSource->getLocation() << "->" << pTarget->getLocation()
                   << what;
    say(tr("%1 follows: %2 - %3")
                    .arg(targetIsStem ? tr("Stem") : tr("Original"),
                            what.join(QStringLiteral(", ")),
                            labelOf(*pTarget)));
}

} // namespace mixxx::stempair
