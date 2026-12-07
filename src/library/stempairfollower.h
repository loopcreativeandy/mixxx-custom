#pragma once

#include <QDateTime>
#include <QHash>
#include <QObject>
#include <QPointer>
#include <QSqlDatabase>
#include <QString>
#include <optional>

#include "track/beats.h"
#include "track/keys.h"
#include "track/track_decl.h"
#include "track/trackid.h"

class QTimer;
class TrackCollectionManager;

/// andy-custom IDEA-36 (Andy 2026-12-07): a stem file and the track it was made
/// from are ONE song. A BPM / beat grid / key Andy sets or approves on either
/// half is given to the other half right away, in Mixxx only (the box gets both
/// as "high" on the next Ctrl+B and writes the MP3 as before). His latest change
/// wins, also at half or double tempo. Analysis results never travel: only his
/// own edits and approvals do, so an analysis can never replace an approved
/// value on the other half. Cues, loops and tags are never touched.
namespace mixxx::stempair {

/// Own table (Andy's DB rule 2026-12-05: own andy_ tables are pre-approved):
///   andy_stem_offset(stem_id INTEGER, original_id INTEGER, offset_s REAL,
///                    correlation REAL, measured_at TEXT, PRIMARY KEY(stem_id, original_id))
/// offset_s = how much later the stem's audio is than the original's (codec delay).
bool ensureOffsetTable(const QSqlDatabase& db);
std::optional<double> cachedOffset(const QSqlDatabase& db, TrackId stemId, TrackId originalId);
bool storeOffset(const QSqlDatabase& db,
        TrackId stemId,
        TrackId originalId,
        double seconds,
        double correlation);

/// What a track looked like the last time the follower saw it.
struct Snapshot {
    BeatsPointer pBeats;
    track::io::key::ChromaticKey key = track::io::key::INVALID;
};
Snapshot snapshotOf(const Track& track);

/// Is a grid / key change Andy's own edit (true) or one that must not travel?
/// Not his: made by the analyzer, made by this follower itself, or the very
/// first grid / key a track gets (that is analysis or a file tag).
bool isOwnGridEdit(const Snapshot& before, const Track& now, bool fromAnalyzer);
bool isOwnKeyEdit(const Snapshot& before, const Track& now, bool fromAnalyzer);

/// The offset to hand copyGridToCounterpart() when copying FROM `sourceIsStem`'s
/// half: the stored offset is stem-later-than-original, so stem -> original is
/// the negative of it.
inline double directedOffset(double stemLaterSeconds, bool sourceIsStem) {
    return sourceIsStem ? -stemLaterSeconds : stemLaterSeconds;
}

/// One half of a pair as the one-off sync sees it (library row + approval row).
struct PairSide {
    TrackId id;
    QString location;
    QString label; // "Artist - Title"
    double bpm = 0;
    track::io::key::ChromaticKey key = track::io::key::INVALID;
    bool approved = false; // approval row approved AND same value as the BPM now
    QDateTime approvedAt;
};
struct Pair {
    PairSide stem;
    PairSide original;
};

/// One line of the one-off sync: `winner`'s grid / key go to the other half.
struct SyncStep {
    TrackId winner;
    bool winnerIsStem = false;
    bool grid = false; // BPMs differ
    bool key = false;  // keys differ
    QString line;      // for the preview list
};

/// Every stem in the library with its original (same lookup as everywhere else).
QList<Pair> loadPairs(const QSqlDatabase& db);

/// Andy 2026-12-07: pairs that differ get the value of the APPROVED half; both
/// approved -> the newer approval; neither -> the original (the file the box and
/// the MP3 know). A half without a BPM never wins the grid. Pairs that agree
/// (BPM within bpmapproval::kTolerance, same key) are left out.
QList<SyncStep> planSync(const QList<Pair>& pairs);

class Follower : public QObject {
    Q_OBJECT
  public:
    Follower(const QSqlDatabase& db,
            TrackCollectionManager* pTrackCollectionManager,
            QObject* pParent = nullptr);
    ~Follower() override;

    /// nullptr before Library made one (tests, early startup).
    static Follower* instance();

    /// A deck (`group`) now holds `pTrack` (nullptr = ejected). Its grid / key
    /// edits are followed from now on.
    void watchDeck(const QString& group, const TrackPointer& pTrack);

    /// Andy changed BPM / key of `pTrack` outside a deck (library column, track
    /// properties). `before` = the track before the change.
    void userEdited(const TrackPointer& pTrack, const Snapshot& before);

    /// Ctrl+K / Ctrl+Shift+K / Ctrl+Alt+K approved these tracks: the other half
    /// gets the same grid (if it differs) and the same approval.
    void followApproval(const TrackPointerList& tracks, bool gridApproved);

    /// Copy `pSource`'s grid (and key) to its counterpart now, approve both.
    /// Used by the edit / approval paths and the one-off sync. The audio offset
    /// is taken from the cache, else measured (off the GUI thread when `async`).
    /// `pBeforeEdit` = the source's grid before Andy's edit: the fallback to line
    /// the two files up when the audio can't be measured.
    /// `approve`: both halves' BPM approved afterwards (Andy's edit / approval;
    /// the one-off sync only when the winning half was approved).
    void follow(const TrackPointer& pSource,
            bool grid,
            bool key,
            bool approve,
            bool gridApproved,
            BeatsPointer pBeforeEdit,
            bool async);

  signals:
    /// One line for the deck notice (e.g. "Stem follows: 97.00 BPM - Artist - Title").
    void notice(const QString& text);

  private:
    struct Pending {
        TrackPointer pTrack;
        BeatsPointer pBeforeEdit;
        bool grid = false;
        bool key = false;
    };
    struct Watched {
        TrackPointer pTrack;
        Snapshot snapshot;
        QMetaObject::Connection beats;
        QMetaObject::Connection key;
    };

    void onChanged(TrackId id, bool fromAnalyzer);
    void schedule(const TrackPointer& pTrack, BeatsPointer pBeforeEdit, bool grid, bool key);
    void flushPending();
    void apply(const TrackPointer& pSource,
            const TrackPointer& pTarget,
            bool grid,
            bool key,
            bool approve,
            bool gridApproved,
            std::optional<double> offset);
    bool isSuppressed(TrackId id) const;

    QSqlDatabase m_db;
    QPointer<TrackCollectionManager> m_pTrackCollectionManager;
    QHash<QString, Watched> m_decks; // by deck group
    QHash<TrackId, Pending> m_pending;
    QHash<TrackId, QDateTime> m_suppressUntil;
    QTimer* m_pDebounce;
};

} // namespace mixxx::stempair
