#pragma once

#include <QHash>
#include <QList>
#include <QMultiHash>
#include <QString>
#include <QStringList>
#include <utility>
#include <vector>

#include "preferences/usersettings.h"
#include "track/trackid.h"

class TrackCollectionManager;

/// Matches the entries of a side file (a standalone SQLite file built on the box and
/// copied next to the music: similarity.sqlite, lyrics.sqlite) to library tracks
/// (andy-custom; shared since CP148, first written for the similarity index in CP95).
///
/// Side-file entries are keyed by a path relative to the music library. The library
/// stores absolute paths from a different machine and OS, so matching works on the
/// longest common trailing path (case-insensitive, either separator), with a file-name
/// fallback that uses the duration to break ties.
class SidecarPathMatcher {
  public:
    /// One library track as far as matching is concerned.
    struct LibraryTrack {
        TrackId trackId;
        QString location;
        double durationSeconds = 0.0;
    };

    /// Lower case, '/' separators - the form every lookup works on.
    static QString normalizePath(const QString& path);
    static QStringList pathSegments(const QString& normalizedPath);

    /// The side file `fileName`: the path configured under `[configGroup] configKey`
    /// if set, else the copy in whichever library directory holds one, else (so a
    /// message can say where it belongs) that name in the first library directory.
    /// Empty when no library directory is configured.
    static QString findFile(const UserSettingsPointer& pConfig,
            TrackCollectionManager* pTrackCollectionManager,
            const QString& fileName,
            const QString& configGroup,
            const QString& configKey);

    /// Every non-deleted library track.
    static QList<LibraryTrack> readLibraryTracks(TrackCollectionManager* pTrackCollectionManager);

    void clear();
    /// Adds a side-file entry; returns its row (rows count up from 0).
    int addEntry(const QString& relPath, double durationSeconds = 0.0);
    int entryCount() const {
        return m_relPaths.size();
    }

    /// Row for `location` by the longest trailing path, or -1.
    int rowForLocation(const QString& location) const;
    /// Row by file name alone; ambiguity is broken on duration, -1 if it stays ambiguous.
    int rowForBasename(const QString& location, double durationSeconds) const;

    /// (track, row) for every library track that matches an entry: all full-path
    /// matches first (in `tracks` order), then the file-name fallbacks, so a full
    /// path match always wins.
    QList<std::pair<TrackId, int>> match(const QList<LibraryTrack>& tracks) const;

  private:
    QList<QString> m_relPaths;
    std::vector<double> m_durations;
    QHash<QString, int> m_rowByRelPath;
    QMultiHash<QString, int> m_rowsByBasename;
    int m_maxPathDepth = 1;
};
