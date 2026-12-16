#pragma once

#include <QDateTime>
#include <QHash>
#include <QObject>
#include <QSqlDatabase>
#include <QString>

#include "track/bargrid.h"
#include "track/track_decl.h"
#include "track/trackid.h"

/// andy-custom (IDEA-29/32/33): storage of the bar grid (ONEs, "Not 4/4", grid approval).
///
/// Our OWN table in mixxxdb (Andy's DB rule 2026-12-05: own `andy_` tables are fine,
/// official tables are never touched):
///   andy_bar_grid(track_id INTEGER PRIMARY KEY, mode INTEGER NOT NULL DEFAULT 0,
///                 ones TEXT NOT NULL DEFAULT '[]', ones_soft INTEGER NOT NULL DEFAULT 0,
///                 approved INTEGER NOT NULL DEFAULT 0, grid_sig TEXT,
///                 changed_at TEXT NOT NULL)
/// Created with CREATE TABLE IF NOT EXISTS by this code - not in schema.xml, no schema
/// version bump - so official Mixxx running on the same DB never sees it. Nothing of it
/// goes into MP3s or the box tag DB (the CP145 DB backup carries it).
namespace mixxx::bargrid {

using RowMap = QHash<TrackId, Row>;
using MarkerMap = QHash<TrackId, Warnings>;

/// CREATE TABLE IF NOT EXISTS - touches no other table.
bool ensureTable(const QSqlDatabase& db);
/// Deletes rows whose track is no longer in `library`. Returns the number removed (-1 on error).
int removeOrphans(const QSqlDatabase& db);
RowMap loadAll(const QSqlDatabase& db);
/// CP192 one-off (Andy 2026-12-08 20:15): rewrites hotcue labels to the new
/// marker symbols (old ❶ downbeat → ↓, old Ⓟ phrase → ❶; migratedMarkerLabel)
/// once per database - flag row in the own table andy_migrations (CREATE IF
/// NOT EXISTS). Only the label TEXT of `cues` rows changes, no schema. Returns
/// the number of cues changed, 0 when already done, -1 on error (retried next start).
int migrateMarkerSymbols(const QSqlDatabase& db);
/// Energy markers one-off (Andy 2026-12-09): typed hotcues whose colour is
/// exactly what the old colour rules gave them get the new colour
/// (recolouredMarker: ONE/start pink, drop purple, voice over ONE). Only the
/// `color` of `cues` rows changes. Same return values as migrateMarkerSymbols.
int migrateEnergyMarkerColours(const QSqlDatabase& db);
/// Upsert one row.
bool storeRow(const QSqlDatabase& db, TrackId id, const Row& row, const QDateTime& time);
bool deleteRow(const QSqlDatabase& db, TrackId id);

QString onesToJson(const QList<double>& ones);
QList<double> onesFromJson(const QString& json);

/// Everything the UI needs about one track's bars.
struct TrackBars {
    Resolved resolved;
    BarCounter counter;
    bool irregular = false; // bars break somewhere (ONEs not 4 beats apart)
    /// ONEs not a multiple of 16 beats apart (phrases break; waveform only).
    bool phraseIrregular = false;
    /// Approved: row approved AND its fingerprint matches the current grid + ONEs.
    bool approved = false;
    QString sig; // current fingerprint (empty without beats)
};

/// The bar-grid cache the UI reads. One instance, owned by Library, main thread.
class Store : public QObject {
    Q_OBJECT
  public:
    /// Creates the table, cleans up orphans and loads the cache.
    Store(const QSqlDatabase& db, QObject* pParent = nullptr);
    ~Store() override;

    /// nullptr before Library made one (tests, early startup).
    static Store* instance();

    /// nullptr = no row.
    const Row* row(TrackId id) const;
    /// DB first, then cache, then changed().
    bool setRow(TrackId id, const Row& row);
    bool removeRow(TrackId id);

    /// Step 5 (IDEA-32): what the BPM / Key cells of the library show for a track.
    /// Tags from `comment` (the library column), markers + approval from the last
    /// live look at the track (a loaded deck, noteLive), else from the startup scan
    /// of the cues table + the row (approval cross-checked against the approved
    /// BPM `bpm`).
    Warnings warnings(TrackId id, const QString& comment, double bpm) const;
    /// A deck computed the warnings of its loaded track - becomes the truth for the
    /// library too. Emits warningsChanged() when something changed.
    void noteLive(TrackId id, const Warnings& warnings);

    /// Step 6 (IDEA-29 SPEC 8): every library track matching a smart-playlist rule
    /// (search `bars:<rule>`), judged like the library cells (warnings() + the row's
    /// mode for "with ONEs"). One read-only pass over library id/comment/bpm.
    QList<TrackId> tracksMatching(PlaylistRule rule) const;

    /// Bumped on every change - renderers use it to drop their cache.
    quint64 generation() const {
        return m_generation;
    }

  signals:
    void changed(TrackId id);
    void warningsChanged(TrackId id);

  private:
    QSqlDatabase m_db;
    RowMap m_rows;
    MarkerMap m_markers;     // startup scan of marker hotcues
    QHash<TrackId, Warnings> m_live; // from loaded decks (tags left out)
    quint64 m_generation = 1;
};

/// Key/tempo-change marker hotcues of every track (read-only look at the cues table).
MarkerMap loadMarkerWarnings(const QSqlDatabase& db);
bool sameWarnings(const Warnings& a, const Warnings& b);

/// Bars of a track from its row (pRow, nullptr = none), cues, comment and beats.
TrackBars computeBars(const Row* pRow,
        const QList<CuePointer>& cues,
        const QString& comment,
        const BeatsPointer& pBeats);
/// Same for a live track, row from Store::instance() (none when there is no store).
TrackBars barsForTrack(const Track& track);

// ---- step 3: setting ONEs (row edits from track/bargrid.h applied to the Store).

/// Quick ways, safe from any thread (engine controls): queued to the Store's thread.
/// A cue (main cue / plain hotcue) was set at `position` → soft ONE if the track has none.
void noteCueSet(const TrackPointer& pTrack, audio::FramePos position);
/// IDEA-43: hotcue 1 moved up for the start marker → its ONE stays at `position` (soft).
void keepOneAt(const TrackPointer& pTrack, audio::FramePos position);
/// "Align beat grid here" at `position` → that beat is the ONE unless explicit ONEs exist.
void noteGridAligned(const TrackPointer& pTrack, audio::FramePos position);

/// UI (main thread). false = nothing changed (no store / no beats / nothing there).
bool setOneAt(const TrackPointer& pTrack, audio::FramePos position);
bool removeOneAt(const TrackPointer& pTrack, audio::FramePos position);
/// Beats menu "Not 4/4 (no ONEs)".
bool setNoOnes(const TrackPointer& pTrack, bool noOnes);

/// Step 5: the warnings of a live track (row from Store::instance()).
Warnings warningsForTrack(const Track& track);
/// Step 6: smart-playlist rule on a live track (the search's match() for dirty tracks).
bool trackMatchesPlaylistRule(PlaylistRule rule, const Track& track);

/// Step 4: "Approve grid" / "Remove grid approval" for one track (main thread).
/// Only the bar-grid row - Library::approveGrid() adds the BPM approval.
/// false = nothing changed (no store / no beats / nothing approved).
bool setGridApproved(const TrackPointer& pTrack, bool approve);

/// Per-widget cache for the waveform renderers (they ask every frame): recomputes
/// only when the track, its beats, its cues, its comment or the store changed.
class BarsCache {
  public:
    /// nullptr track → empty bars.
    const TrackBars& get(const TrackPointer& pTrack);

  private:
    const Track* m_pTrack = nullptr;
    BeatsPointer m_pBeats; // held, so a freed grid can't reuse the address
    quint64 m_generation = 0;
    size_t m_cueKey = 0;
    QString m_comment;
    TrackBars m_bars;
    bool m_valid = false;
};

} // namespace mixxx::bargrid
