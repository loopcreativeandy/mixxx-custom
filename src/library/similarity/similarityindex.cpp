#include "library/similarity/similarityindex.h"

#include <QDir>
#include <QFileInfo>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QStringList>
#include <QUuid>
#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

#include "library/dao/directorydao.h"
#include "library/queryutil.h"
#include "library/trackcollection.h"
#include "library/trackcollectionmanager.h"
#include "util/fpclassify.h"
#include "util/logger.h"

namespace {

const mixxx::Logger kLogger("SimilarityIndex");

const QString kIndexFileName = QStringLiteral("similarity.sqlite");

// [Similarity] settings. There is no preferences page yet, so these are read from
// mixxx.cfg; every one of them has a working default.
const char* kConfigGroup = "[Similarity]";
const char* kConfigIndexPath = "index_path";
const char* kConfigResultCount = "result_count";
const char* kConfigMinScore = "min_score";
const char* kConfigMinResults = "min_results";
const char* kConfigMinDuration = "min_duration_seconds";
const char* kConfigMaxDuration = "max_duration_seconds";
const char* kConfigExcludedDirs = "excluded_directories";

constexpr int kDefaultResultCount = 50;
// Andy, 2026-09-23: the Similar view shows every track at or above this
// similarity, however many that is. Measured on a real DJ library's index:
// median 86 hits per seed, 6 % of seeds get none, the busiest 643.
constexpr double kDefaultMinScore = 0.9;
// ...but never fewer than this many, so the view is not empty for a track
// with no close neighbours (Andy, same day).
constexpr int kDefaultMinResults = 10;
// A duration window is the only filter available without a dedicated tag, and it can
// only honestly catch the extremes: silence clips and spoken excerpts at the bottom,
// hour-long recordings at the top. Measured against a real library, anything narrower
// starts dropping short edits and long remixes that are perfectly good tracks.
constexpr double kDefaultMinDurationSeconds = 45.0;
constexpr double kDefaultMaxDurationSeconds = 900.0;
const QString kDefaultExcludedDirs = QStringLiteral("sets");

/// Re-reading the library for every right-click would be wasteful, keeping the mapping
/// forever would go stale as tracks are added. One second is imperceptible either way.
constexpr qint64 kMappingMaxAgeMs = 1000;

/// -1 if there is no such file.
qint64 modifiedMs(const QString& filePath) {
    const QFileInfo info(filePath);
    return info.exists() ? info.lastModified().toMSecsSinceEpoch() : -1;
}

} // anonymous namespace

SimilarityIndex::SimilarityIndex(UserSettingsPointer pConfig)
        : m_pConfig(std::move(pConfig)),
          m_pTrackCollectionManager(nullptr),
          m_loadAttempted(false),
          m_loaded(false),
          m_useTestLibrary(false),
          m_fileModifiedMs(-1),
          m_dimension(0),
          m_mappingValid(false),
          m_libraryTrackCount(0) {
}

SimilarityIndex::~SimilarityIndex() = default;

int SimilarityIndex::resultCount() const {
    const int count = m_pConfig
            ? m_pConfig->getValue(ConfigKey(kConfigGroup, kConfigResultCount),
                      kDefaultResultCount)
            : kDefaultResultCount;
    return std::clamp(count, 1, 1000);
}

double SimilarityIndex::minScore() const {
    const double minScore = m_pConfig
            ? m_pConfig->getValue(ConfigKey(kConfigGroup, kConfigMinScore),
                      kDefaultMinScore)
            : kDefaultMinScore;
    // util_isfinite() first: under -ffast-math neither std::clamp nor a plain
    // range test rejects a NaN (clang folds `x >= -1 && x <= 1` into a fabs
    // compare that a NaN passes; macOS x64 CI). fpclassify.cpp is built
    // without -ffast-math.
    if (util_isfinite(minScore) && minScore >= -1.0 && minScore <= 1.0) {
        return minScore;
    }
    return kDefaultMinScore;
}

int SimilarityIndex::minResults() const {
    const int minResults = m_pConfig
            ? m_pConfig->getValue(ConfigKey(kConfigGroup, kConfigMinResults),
                      kDefaultMinResults)
            : kDefaultMinResults;
    return std::clamp(minResults, 0, 1000);
}

void SimilarityIndex::invalidate() {
    m_loadAttempted = false;
    m_loaded = false;
    m_mappingValid = false;
}

// ---------------------------------------------------------------------- loading

QString SimilarityIndex::findIndexFile() const {
    return SidecarPathMatcher::findFile(m_pConfig,
            m_pTrackCollectionManager,
            kIndexFileName,
            QString::fromLatin1(kConfigGroup),
            QString::fromLatin1(kConfigIndexPath));
}

bool SimilarityIndex::loadVectors(const QString& filePath) {
    m_vectors.clear();
    m_paths.clear();
    m_dimension = 0;
    m_filePath = filePath;
    m_fileModifiedMs = modifiedMs(filePath);
    m_error.clear();
    m_builtAt.clear();
    m_sourceRoot.clear();

    if (filePath.isEmpty()) {
        m_error = QObject::tr("No music library directory is configured.");
        return false;
    }
    if (!QFileInfo::exists(filePath)) {
        m_error = QObject::tr("No similarity index found.");
        return false;
    }

    // Its own connection, read-only: the shared Mixxx database is never touched.
    const QString connectionName =
            QStringLiteral("similarity-") + QUuid::createUuid().toString();
    bool ok = false;
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connectionName);
        db.setDatabaseName(filePath);
        db.setConnectOptions(QStringLiteral("QSQLITE_OPEN_READONLY"));
        if (!db.open()) {
            m_error = QObject::tr("The similarity index could not be opened.");
            kLogger.warning() << "Failed to open index:" << db.lastError().text();
        } else {
            QSqlQuery metaQuery(db);
            if (metaQuery.exec(QStringLiteral("SELECT key, value FROM meta"))) {
                while (metaQuery.next()) {
                    const QString key = metaQuery.value(0).toString();
                    const QString value = metaQuery.value(1).toString();
                    if (key == QLatin1String("dim")) {
                        m_dimension = value.toInt();
                    } else if (key == QLatin1String("built_at")) {
                        m_builtAt = value;
                    } else if (key == QLatin1String("library_root")) {
                        m_sourceRoot = value;
                    }
                }
            }
            if (m_dimension <= 0) {
                m_error = QObject::tr("The similarity index is unreadable.");
                kLogger.warning() << "Index has no usable vector size";
            } else {
                QSqlQuery query(db);
                query.setForwardOnly(true);
                if (!query.exec(QStringLiteral(
                            "SELECT rel_path, duration, vec FROM vectors"))) {
                    m_error = QObject::tr("The similarity index is unreadable.");
                    LOG_FAILED_QUERY(query);
                } else {
                    const int expectedBytes = m_dimension * static_cast<int>(sizeof(float));
                    int skipped = 0;
                    while (query.next()) {
                        const QByteArray blob = query.value(2).toByteArray();
                        if (blob.size() != expectedBytes) {
                            ++skipped;
                            continue;
                        }
                        const float* pFloats =
                                reinterpret_cast<const float*>(blob.constData());
                        m_vectors.insert(m_vectors.end(), pFloats, pFloats + m_dimension);
                        m_paths.addEntry(query.value(0).toString(),
                                query.value(1).isNull() ? 0.0 : query.value(1).toDouble());
                    }
                    if (skipped > 0) {
                        kLogger.warning()
                                << "Skipped" << skipped << "vectors of unexpected size";
                    }
                    ok = m_paths.entryCount() > 0;
                    if (!ok) {
                        m_error = QObject::tr("The similarity index is empty.");
                    }
                }
            }
        }
    }
    QSqlDatabase::removeDatabase(connectionName);
    return ok;
}

bool SimilarityIndex::ensureLoaded() {
    if (m_loadAttempted && !m_filePath.isEmpty() &&
            modifiedMs(m_filePath) != m_fileModifiedMs) {
        // The box sync swapped in a newer (or the first) file: no restart needed.
        m_loadAttempted = false;
    }
    if (m_loadAttempted) {
        return m_loaded;
    }
    m_loadAttempted = true;
    m_loaded = loadVectors(findIndexFile());
    m_mappingValid = false;
    if (m_loaded) {
        kLogger.info() << "Loaded" << m_paths.entryCount() << "vectors of size" << m_dimension;
    }
    return m_loaded;
}

bool SimilarityIndex::openForTesting(const QString& filePath) {
    m_loadAttempted = true;
    m_loaded = loadVectors(filePath);
    m_mappingValid = false;
    return m_loaded;
}

void SimilarityIndex::setLibraryTracksForTesting(const QList<LibraryTrack>& tracks) {
    m_useTestLibrary = true;
    m_testLibraryTracks = tracks;
    m_mappingValid = false;
}

// --------------------------------------------------------------------- matching

void SimilarityIndex::matchLibrary(const QList<LibraryTrack>& tracks) {
    m_rowByTrackId.clear();
    m_durationByTrackId.clear();
    m_excludedByTrackId.clear();
    m_trackIdsByRow.clear();
    m_trackIdsByRow.resize(m_paths.entryCount());
    m_libraryTrackCount = tracks.size();

    QStringList excludedDirs;
    const QString configured = m_pConfig
            ? m_pConfig->getValue(
                      ConfigKey(kConfigGroup, kConfigExcludedDirs), kDefaultExcludedDirs)
            : kDefaultExcludedDirs;
    const QStringList configuredDirs = configured.split(QChar(','), Qt::SkipEmptyParts);
    for (const QString& dir : configuredDirs) {
        const QString trimmed = dir.trimmed().toLower();
        if (!trimmed.isEmpty()) {
            excludedDirs.append(trimmed);
        }
    }

    for (const LibraryTrack& track : tracks) {
        m_durationByTrackId.insert(track.trackId, track.durationSeconds);
        const QStringList segments = SidecarPathMatcher::pathSegments(
                SidecarPathMatcher::normalizePath(track.location));
        bool excluded = false;
        // The last segment is the file name, so stop before it.
        for (int i = 0; i + 1 < segments.size(); ++i) {
            if (excludedDirs.contains(segments.at(i))) {
                excluded = true;
                break;
            }
        }
        m_excludedByTrackId.insert(track.trackId, excluded);
    }
    const auto matches = m_paths.match(tracks);
    for (const auto& [trackId, row] : matches) {
        m_rowByTrackId.insert(trackId, row);
        m_trackIdsByRow[row].append(trackId);
    }

    m_mappingValid = true;
    m_mappingAge.start();
}

void SimilarityIndex::ensureLibraryMapping() {
    if (m_mappingValid && m_mappingAge.isValid() &&
            m_mappingAge.elapsed() < kMappingMaxAgeMs) {
        return;
    }
    matchLibrary(m_useTestLibrary
                    ? m_testLibraryTracks
                    : SidecarPathMatcher::readLibraryTracks(m_pTrackCollectionManager));
}

// ---------------------------------------------------------------------- queries

bool SimilarityIndex::isEligibleResult(TrackId trackId) const {
    if (m_excludedByTrackId.value(trackId, false)) {
        return false;
    }
    const double duration = m_durationByTrackId.value(trackId, 0.0);
    if (duration <= 0.0) {
        // Unanalyzed or unknown length: no reason to hide it.
        return true;
    }
    const double minDuration = m_pConfig
            ? m_pConfig->getValue(ConfigKey(kConfigGroup, kConfigMinDuration),
                      kDefaultMinDurationSeconds)
            : kDefaultMinDurationSeconds;
    const double maxDuration = m_pConfig
            ? m_pConfig->getValue(ConfigKey(kConfigGroup, kConfigMaxDuration),
                      kDefaultMaxDurationSeconds)
            : kDefaultMaxDurationSeconds;
    if (minDuration > 0.0 && duration < minDuration) {
        return false;
    }
    if (maxDuration > 0.0 && duration > maxDuration) {
        return false;
    }
    return true;
}

// static
TrackId SimilarityIndex::chooseSeed(TrackId ownTrackId,
        bool isStemFile,
        TrackId originalTrackId,
        const std::function<bool(TrackId)>& hasVector) {
    if (ownTrackId.isValid() && hasVector(ownTrackId)) {
        return ownTrackId;
    }
    if (isStemFile && originalTrackId.isValid() && originalTrackId != ownTrackId &&
            hasVector(originalTrackId)) {
        return originalTrackId;
    }
    return TrackId();
}

bool SimilarityIndex::hasVectorFor(TrackId trackId) {
    if (!trackId.isValid() || !ensureLoaded()) {
        return false;
    }
    ensureLibraryMapping();
    return m_rowByTrackId.contains(trackId);
}

QList<SimilarityIndex::Neighbour> SimilarityIndex::nearestAbove(
        TrackId seedTrackId, double minScore, int minCount) {
    QList<Neighbour> results = nearest(seedTrackId, std::numeric_limits<int>::max());
    int keep = 0;
    while (keep < results.size() &&
            (keep < minCount || results.at(keep).score >= minScore)) {
        ++keep;
    }
    results.resize(keep);
    return results;
}

QList<SimilarityIndex::Neighbour> SimilarityIndex::nearest(TrackId seedTrackId, int count) {
    QList<Neighbour> results;
    if (count <= 0 || !seedTrackId.isValid() || !ensureLoaded()) {
        return results;
    }
    ensureLibraryMapping();
    const int seedRow = m_rowByTrackId.value(seedTrackId, -1);
    if (seedRow < 0) {
        return results;
    }

    const int rowCount = m_paths.entryCount();
    const float* pSeed = &m_vectors[static_cast<size_t>(seedRow) * m_dimension];
    QList<Neighbour> candidates;
    candidates.reserve(rowCount);
    for (int row = 0; row < rowCount; ++row) {
        if (row == seedRow || m_trackIdsByRow[row].isEmpty()) {
            continue;
        }
        const float* pOther = &m_vectors[static_cast<size_t>(row) * m_dimension];
        // Both vectors are unit length, so this dot product is the cosine similarity.
        double score = 0.0;
        for (int i = 0; i < m_dimension; ++i) {
            score += static_cast<double>(pSeed[i]) * static_cast<double>(pOther[i]);
        }
        for (const TrackId& trackId : m_trackIdsByRow.at(row)) {
            if (trackId == seedTrackId || !isEligibleResult(trackId)) {
                continue;
            }
            candidates.append(Neighbour{trackId, score});
        }
    }

    const int wanted = std::min(count, static_cast<int>(candidates.size()));
    std::partial_sort(candidates.begin(),
            candidates.begin() + wanted,
            candidates.end(),
            [](const Neighbour& lhs, const Neighbour& rhs) {
                if (lhs.score != rhs.score) {
                    return lhs.score > rhs.score;
                }
                // Stable order for ties so repeated queries agree.
                return lhs.trackId < rhs.trackId;
            });
    results.reserve(wanted);
    for (int i = 0; i < wanted; ++i) {
        results.append(candidates.at(i));
    }
    return results;
}

SimilarityIndex::Status SimilarityIndex::status() {
    Status status;
    status.loaded = ensureLoaded();
    status.filePath = m_filePath;
    status.error = m_error;
    status.builtAt = m_builtAt;
    status.sourceRoot = m_sourceRoot;
    status.vectorCount = m_paths.entryCount();
    if (!status.loaded) {
        return status;
    }
    ensureLibraryMapping();
    status.libraryTrackCount = m_libraryTrackCount;
    status.matchedCount = m_rowByTrackId.size();
    int claimed = 0;
    for (const QList<TrackId>& trackIds : std::as_const(m_trackIdsByRow)) {
        if (!trackIds.isEmpty()) {
            ++claimed;
        }
    }
    status.unclaimedCount = status.vectorCount - claimed;
    return status;
}
