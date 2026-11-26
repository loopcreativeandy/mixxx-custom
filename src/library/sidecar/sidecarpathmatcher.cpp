#include "library/sidecar/sidecarpathmatcher.h"

#include <QDir>
#include <QFileInfo>
#include <QSqlQuery>
#include <algorithm>
#include <cmath>

#include "library/dao/directorydao.h"
#include "library/queryutil.h"
#include "library/trackcollection.h"
#include "library/trackcollectionmanager.h"

namespace {

/// Longest trailing path segment sequence tried when matching, as a safety net in case
/// an index ever holds a very deep relative path.
constexpr int kMaxPathDepth = 8;
/// Two files are considered the same length within this tolerance. Decoders disagree
/// slightly on MP3 duration, so an exact comparison would be useless.
constexpr double kDurationToleranceSeconds = 2.0;

} // anonymous namespace

QString SidecarPathMatcher::normalizePath(const QString& path) {
    // Replace separators explicitly rather than with QDir::fromNativeSeparators(), which
    // is a no-op on anything but Windows: the index is built on one platform and read on
    // another, so both spellings have to work everywhere.
    QString normalized = path;
    normalized.replace(QChar('\\'), QChar('/'));
    return normalized.toLower();
}

QStringList SidecarPathMatcher::pathSegments(const QString& normalizedPath) {
    return normalizedPath.split(QChar('/'), Qt::SkipEmptyParts);
}

QString SidecarPathMatcher::findFile(const UserSettingsPointer& pConfig,
        TrackCollectionManager* pTrackCollectionManager,
        const QString& fileName,
        const QString& configGroup,
        const QString& configKey) {
    if (pConfig) {
        const QString configured = pConfig->getValue(ConfigKey(configGroup, configKey));
        if (!configured.isEmpty()) {
            return configured;
        }
    }
    // Otherwise: next to the music, in whichever library directory holds it.
    VERIFY_OR_DEBUG_ASSERT(pTrackCollectionManager) {
        return QString();
    }
    const QList<mixxx::FileInfo> dirs = pTrackCollectionManager->internalCollection()
                                                ->getDirectoryDAO()
                                                .loadAllDirectories();
    for (const auto& dirInfo : dirs) {
        const QString candidate = QDir(dirInfo.location()).filePath(fileName);
        if (QFileInfo::exists(candidate)) {
            return candidate;
        }
    }
    if (dirs.isEmpty()) {
        return QString();
    }
    // Nothing found: name the first directory so the message can say where to put it.
    return QDir(dirs.first().location()).filePath(fileName);
}

QList<SidecarPathMatcher::LibraryTrack> SidecarPathMatcher::readLibraryTracks(
        TrackCollectionManager* pTrackCollectionManager) {
    QList<LibraryTrack> tracks;
    VERIFY_OR_DEBUG_ASSERT(pTrackCollectionManager) {
        return tracks;
    }
    QSqlQuery query(pTrackCollectionManager->internalCollection()->database());
    query.setForwardOnly(true);
    query.prepare(QStringLiteral(
            "SELECT library.id, track_locations.location, library.duration "
            "FROM library INNER JOIN track_locations "
            "ON library.location = track_locations.id "
            "WHERE library.mixxx_deleted = 0 AND track_locations.fs_deleted = 0"));
    if (!query.exec()) {
        LOG_FAILED_QUERY(query);
        return tracks;
    }
    while (query.next()) {
        LibraryTrack track;
        track.trackId = TrackId(query.value(0));
        track.location = query.value(1).toString();
        track.durationSeconds = query.value(2).toDouble();
        if (track.trackId.isValid() && !track.location.isEmpty()) {
            tracks.append(track);
        }
    }
    return tracks;
}

void SidecarPathMatcher::clear() {
    m_relPaths.clear();
    m_durations.clear();
    m_rowByRelPath.clear();
    m_rowsByBasename.clear();
    m_maxPathDepth = 1;
}

int SidecarPathMatcher::addEntry(const QString& relPath, double durationSeconds) {
    const QString normalized = normalizePath(relPath);
    const int row = m_relPaths.size();
    m_relPaths.append(normalized);
    m_durations.push_back(durationSeconds);
    m_rowByRelPath.insert(normalized, row);
    const QStringList segments = pathSegments(normalized);
    if (!segments.isEmpty()) {
        m_rowsByBasename.insert(segments.last(), row);
        m_maxPathDepth = std::min(kMaxPathDepth,
                std::max(m_maxPathDepth, static_cast<int>(segments.size())));
    }
    return row;
}

int SidecarPathMatcher::rowForLocation(const QString& location) const {
    const QStringList segments = pathSegments(normalizePath(location));
    // Longest suffix first: the more path segments agree, the less room there is for a
    // same-named file somewhere else in the library to win.
    const int maxDepth = std::min(m_maxPathDepth, static_cast<int>(segments.size()));
    for (int depth = maxDepth; depth >= 1; --depth) {
        const QString candidate =
                segments.mid(segments.size() - depth).join(QChar('/'));
        const auto it = m_rowByRelPath.constFind(candidate);
        if (it != m_rowByRelPath.constEnd()) {
            return it.value();
        }
    }
    return -1;
}

int SidecarPathMatcher::rowForBasename(const QString& location, double durationSeconds) const {
    const QStringList segments = pathSegments(normalizePath(location));
    if (segments.isEmpty()) {
        return -1;
    }
    const QList<int> rows = m_rowsByBasename.values(segments.last());
    if (rows.size() == 1) {
        return rows.first();
    }
    if (rows.isEmpty() || durationSeconds <= 0.0) {
        return -1;
    }
    // Several files share this name. Duration is the only thing left to tell them
    // apart, and it has to be unambiguous or the match is a guess.
    int match = -1;
    for (int row : rows) {
        const double indexDuration = m_durations[static_cast<size_t>(row)];
        if (indexDuration <= 0.0) {
            continue;
        }
        if (std::abs(indexDuration - durationSeconds) <= kDurationToleranceSeconds) {
            if (match >= 0) {
                return -1;
            }
            match = row;
        }
    }
    return match;
}

QList<std::pair<TrackId, int>> SidecarPathMatcher::match(const QList<LibraryTrack>& tracks) const {
    QList<std::pair<TrackId, int>> matches;
    QList<const LibraryTrack*> unmatched;
    for (const LibraryTrack& track : tracks) {
        const int row = rowForLocation(track.location);
        if (row >= 0) {
            matches.append({track.trackId, row});
        } else {
            unmatched.append(&track);
        }
    }
    // The file-name fallback runs second so a full path match always wins.
    for (const LibraryTrack* pTrack : unmatched) {
        const int row = rowForBasename(pTrack->location, pTrack->durationSeconds);
        if (row >= 0) {
            matches.append({pTrack->trackId, row});
        }
    }
    return matches;
}
