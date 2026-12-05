#pragma once

#include <QDateTime>
#include <QHash>
#include <QList>
#include <QObject>
#include <QSqlDatabase>
#include <QString>
#include <QStringList>

#include "track/trackid.h"

/// andy-custom CP162 (IDEA-27): "approved" BPM vs. a BPM Mixxx only analysed.
///
/// Our OWN table in mixxxdb (Andy's DB rule 2026-12-05: own `andy_` tables are fine,
/// official tables are never touched):
///   andy_bpm_approved(track_id INTEGER PRIMARY KEY, bpm REAL NOT NULL,
///                     approved_at TEXT NOT NULL, approved INTEGER NOT NULL DEFAULT 1)
/// Created with CREATE TABLE IF NOT EXISTS by this code - not in schema.xml, no schema
/// version bump - so official Mixxx running on the same DB never sees it.
///
/// A BPM is approved when its row says approved=1 AND the stored value equals the
/// track's current BPM (within kTolerance). Anything that changes the BPM later
/// (official Mixxx, re-analysis, an edit) breaks the match → grey again by itself.
/// "Remove BPM approval" keeps the row with approved=0: the box auto-approve at
/// Ctrl+B must not undo that for the same value.
/// Independent of Mixxx's bpm_lock (which freezes the beat grid too).
namespace mixxx::bpmapproval {

constexpr double kTolerance = 0.005;

struct Entry {
    double bpm = 0;
    bool approved = false;
};
using EntryMap = QHash<TrackId, Entry>;

enum class State {
    NoBpm,       // track has no BPM: displayed as always
    Approved,    // row approved + same value
    NotApproved, // no row, or the value moved on
    Removed,     // Andy removed the approval of exactly this value
};

/// Same value for approval purposes (|a - b| <= kTolerance).
bool sameBpm(double a, double b);
/// The state of a track whose current BPM is `bpm`, given its row (nullptr = none).
State stateOf(const Entry* pEntry, double bpm);

/// The box keeps Andy's BPMs as whole numbers (the MP3 gets the rounded value):
/// Mixxx's BPM matches when rounded to a whole number it equals the box value
/// (71.5 → 72 matches 72; 82.6 → 83 does not match 82). A box value with decimals
/// also matches the same value directly.
bool matchesBoxBpm(double mixxxBpm, double boxBpm);

/// CREATE TABLE IF NOT EXISTS - touches no other table.
bool ensureTable(const QSqlDatabase& db);
/// Deletes rows whose track is no longer in `library`. Returns the number removed
/// (-1 on error).
int removeOrphans(const QSqlDatabase& db);
/// All rows.
EntryMap loadAll(const QSqlDatabase& db);
/// Upserts rows (track id → BPM) with the given approved flag, one transaction.
bool storeRows(const QSqlDatabase& db,
        const QHash<TrackId, double>& bpms,
        bool approved,
        const QDateTime& time);

/// One Mixxx track for the Ctrl+B comparison.
struct TrackBpm {
    TrackId id;
    QString relpath; // box relpath ('/' separators); empty = outside library_root
    double bpm = 0;
    QString label; // "Artist - Title" for the summary
};

struct AutoApproveResult {
    QHash<TrackId, double> approve; // newly approved (Mixxx's own value)
    QStringList mismatches;         // "Artist - Title: Mixxx 97.53, box 96"
    int alreadyApproved = 0;
    int keptRemoved = 0; // Andy removed the approval of this value → left alone
};

/// Spec point 5: for every track whose relpath the box has a HIGH (Andy's) BPM for:
/// Mixxx BPM rounded == box → approve with Mixxx's value (Mixxx's BPM is never
/// changed); otherwise → listed. Tracks without a Mixxx BPM are skipped. relpaths
/// are compared case-insensitively (Windows paths).
AutoApproveResult autoApprove(const QList<TrackBpm>& tracks,
        const QHash<QString, double>& boxHighBpms,
        const EntryMap& current);

/// The approval cache the UI reads (library BPM column, deck BPM displays). One
/// instance, owned by Library, lives in the main thread.
class Store : public QObject {
    Q_OBJECT
  public:
    /// Creates the table, cleans up orphans and loads the cache.
    Store(const QSqlDatabase& db, QObject* pParent = nullptr);
    ~Store() override;

    /// nullptr before Library made one (tests, early startup).
    static Store* instance();

    State state(TrackId id, double bpm) const;
    bool isApproved(TrackId id, double bpm) const {
        return state(id, bpm) == State::Approved;
    }
    const EntryMap& entries() const {
        return m_entries;
    }

    /// approve=true: rows approved with these values; false: approval removed
    /// (row kept with approved=0, see above). DB first, then cache, then changed().
    bool setApproved(const QHash<TrackId, double>& bpms, bool approve);

  signals:
    void changed();

  private:
    QSqlDatabase m_db;
    EntryMap m_entries;
};

} // namespace mixxx::bpmapproval
