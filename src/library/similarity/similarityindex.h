#pragma once

#include <QElapsedTimer>
#include <QHash>
#include <QList>
#include <QMultiHash>
#include <QString>
#include <functional>
#include <vector>

#include "library/sidecar/sidecarpathmatcher.h"
#include "preferences/usersettings.h"
#include "track/trackid.h"

class TrackCollectionManager;

/// Nearest-neighbour lookup over an external similarity index (andy-custom).
///
/// The index is a standalone SQLite file of L2-normalized float vectors keyed by a
/// path relative to the music library, built outside Mixxx and copied in alongside
/// the music. Deliberately not a table in mixxxdb.sqlite: adding one would raise the
/// required schema version and lock other Mixxx builds out of the same database.
///
/// Because the vectors are normalized, the dot product *is* the cosine similarity, so
/// a full scan is one matrix-vector product - well under a millisecond for a personal
/// library. There is no approximate-nearest-neighbour structure and no worker thread;
/// queries run straight on the calling thread.
///
/// Nothing is written, ever: the file is opened read-only.
class SimilarityIndex {
  public:
    /// One library track as far as this class is concerned.
    using LibraryTrack = SidecarPathMatcher::LibraryTrack;

    struct Neighbour {
        TrackId trackId;
        double score = 0.0;
    };

    /// What to show the user about the index - it is copied in by hand, so it can be
    /// absent, out of date, or from a different library.
    struct Status {
        bool loaded = false;
        QString filePath;
        QString error;
        QString builtAt;
        QString sourceRoot;
        int vectorCount = 0;
        int libraryTrackCount = 0;
        /// Library tracks that were matched to a vector.
        int matchedCount = 0;
        /// Vectors that no library track claimed (removed or renamed files).
        int unclaimedCount = 0;
    };

    explicit SimilarityIndex(UserSettingsPointer pConfig);
    ~SimilarityIndex();

    /// Number of results a query returns, from the config.
    int resultCount() const;

    /// Lowest similarity the Similar view shows (andy-custom, 2026-09-23):
    /// `[Similarity] min_score` in mixxx.cfg, default 0.9.
    double minScore() const;

    /// Fewest results the Similar view shows even below minScore():
    /// `[Similarity] min_results`, default 10.
    int minResults() const;

    /// True if `trackId` can be used as a seed. Triggers the lazy load.
    bool hasVectorFor(TrackId trackId);

    /// Which track's vector stands in for `ownTrackId` as a seed (andy-custom,
    /// 2026-09-23). Its own vector if it has one; otherwise, for a stem file,
    /// the vector of the original it was generated from - stems are the same
    /// recording, but the index is built from the originals. Invalid if neither
    /// has a vector.
    static TrackId chooseSeed(TrackId ownTrackId,
            bool isStemFile,
            TrackId originalTrackId,
            const std::function<bool(TrackId)>& hasVector);

    /// The `count` most similar tracks, best first, seed excluded. Empty when the
    /// seed has no vector or the index is unavailable.
    QList<Neighbour> nearest(TrackId seedTrackId, int count);

    /// Every track with a similarity of at least `minScore`, best first, seed
    /// excluded - but at least the `minCount` closest ones, whatever their score.
    QList<Neighbour> nearestAbove(TrackId seedTrackId, double minScore, int minCount = 0);

    /// Status for the sidebar's empty state. Triggers the lazy load.
    Status status();

    /// Forces the next call to re-read the file and re-match the library.
    void invalidate();

    // --- Seams for testing: these bypass the config and the track collection.

    /// Open an index file explicitly instead of looking for it in the library.
    bool openForTesting(const QString& filePath);
    /// Supply the library instead of querying the track collection.
    void setLibraryTracksForTesting(const QList<LibraryTrack>& tracks);

    void setTrackCollectionManager(TrackCollectionManager* pTrackCollectionManager) {
        m_pTrackCollectionManager = pTrackCollectionManager;
    }

  private:
    /// Loads the vectors if that has not happened yet; returns false if unavailable.
    /// Reads the file again when it changed (the box sync swaps in a newer one).
    bool ensureLoaded();
    /// Re-reads the library and re-matches it against the vectors when stale.
    void ensureLibraryMapping();

    bool loadVectors(const QString& filePath);
    QString findIndexFile() const;
    void matchLibrary(const QList<LibraryTrack>& tracks);

    bool isEligibleResult(TrackId trackId) const;

    const UserSettingsPointer m_pConfig;
    TrackCollectionManager* m_pTrackCollectionManager;

    bool m_loadAttempted;
    bool m_loaded;
    bool m_useTestLibrary;
    QString m_filePath;
    qint64 m_fileModifiedMs;
    QString m_error;
    QString m_builtAt;
    QString m_sourceRoot;

    int m_dimension;
    /// Row-major, m_dimension floats per row.
    std::vector<float> m_vectors;
    /// Index row <-> relative path; matches library locations to rows (CP148: shared
    /// with the lyrics index).
    SidecarPathMatcher m_paths;

    QElapsedTimer m_mappingAge;
    bool m_mappingValid;
    QHash<TrackId, int> m_rowByTrackId;
    QList<QList<TrackId>> m_trackIdsByRow;
    QHash<TrackId, double> m_durationByTrackId;
    QHash<TrackId, bool> m_excludedByTrackId;
    int m_libraryTrackCount;
    QList<LibraryTrack> m_testLibraryTracks;
};
