#pragma once

#include <QDateTime>
#include <QHash>
#include <QObject>
#include <QPointer>
#include <QSqlDatabase>
#include <QString>
#include <optional>

#include <functional>

#include "library/stemoriginal.h"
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
/// value on the other half. Tags are never touched.
/// CP225 (Andy 2026-12-24): a BPM he corrects or approves leaves the beats of the
/// other half where they are when that half already has this BPM. Moving the
/// beats and approving the grid still go over.
///
/// B3 (Andy 2026-12-06) + N2 (2026-12-08): the same for hotcues 1-16 incl. loops: a
/// slot he sets, moves, relabels, recolours or deletes on a deck is given to
/// the other half right away, moved by the audio offset. Hotcues 17+, main
/// cue and intro/outro stay per file.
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
/// CP232: the audio of one half was replaced, so the delay is measured again.
void forgetOffset(const QSqlDatabase& db, TrackId trackId);

/// CP237 (Andy 2026-12-27): what changed on an original while its stem was hidden
/// with the external drive. The stem gets it when the drive is back.
struct CatchUp {
    bool grid = false;
    bool key = false;
    bool approve = false;
    bool gridApproved = false;
    bool beatsMoved = false; // not only the BPM: the beats go over in any case
    QList<int> hotcues;         // his own edits, slots 0-15
    QList<int> analyzerHotcues; // written by an analysis

    bool isEmpty() const {
        return !grid && !key && hotcues.isEmpty() && analyzerHotcues.isEmpty();
    }
};

/// Own table: andy_stem_catch_up(original_id INTEGER PRIMARY KEY, grid, key, approve,
/// grid_approved, beats_moved INTEGER, hotcues, analyzer_hotcues TEXT)
CatchUp loadCatchUp(const QSqlDatabase& db, TrackId originalId);
/// Empty = nothing left to do, the row goes.
bool storeCatchUp(const QSqlDatabase& db, TrackId originalId, const CatchUp& catchUp);

/// What a track looked like the last time the follower saw it.
struct Snapshot {
    BeatsPointer pBeats;
    track::io::key::ChromaticKey key = track::io::key::INVALID;
    double bpm = 0;
};
Snapshot snapshotOf(const Track& track);

/// Is a grid / key change Andy's own edit (true) or one that must not travel?
/// Not his: made by the analyzer, made by this follower itself, or the very
/// first grid / key a track gets (that is analysis or a file tag).
bool isOwnGridEdit(const Snapshot& before, const Track& now, bool fromAnalyzer);
bool isOwnKeyEdit(const Snapshot& before, const Track& now, bool fromAnalyzer);
/// CP225: a grid edit that kept the BPM = he moved the beats (false: he corrected the BPM).
bool isBeatShift(const Snapshot& before, const Track& now);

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
    double durationSeconds = 0;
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
    bool gridApproved = false; // CP225: the winner's grid approval goes over too
    QString line;      // for the preview list
};

/// Every stem in the library with its original (same lookup as everywhere else).
QList<Pair> loadPairs(const QSqlDatabase& db);

/// Andy 2026-12-07: pairs that differ get the value of the APPROVED half; both
/// approved -> the newer approval; neither -> the original (the file the box and
/// the MP3 know). A half without a BPM never wins the grid. Pairs that agree
/// (BPM within bpmapproval::kTolerance, same key) are left out.
QList<SyncStep> planSync(const QList<Pair>& pairs);

/// CP225: beats of the two halves further apart than this (audio delay taken
/// off) sit at different places. Pairs that agree are within a few ms.
constexpr double kBeatShiftToleranceSeconds = 0.03;

/// How much later the beats of `stem` come than those of `original`, `offsetSeconds`
/// (how much later the stem's audio is) taken off; at most half a beat either way.
/// Median of five places in the song. nullopt = a grid has no beat there.
std::optional<double> beatShiftSeconds(const Beats& original,
        const Beats& stem,
        double durationSeconds,
        double offsetSeconds);

/// CP225: a pair with the same BPM whose beats sit at different places.
struct ShiftedPair {
    Pair pair;
    double seconds = 0;   // how much later the stem's beats are
    bool atLeast = false; // the audio couldn't be measured: at least that much
};

/// "Artist - Title: 92.00 BPM on both, the stem's beats are 164 ms early".
QString shiftLine(const ShiftedPair& shifted);
/// CP225: his approved grid says which half has the right beats: the other one gets
/// them. Not when both or none are approved (nullopt): then only he can tell.
std::optional<SyncStep> planShift(
        const ShiftedPair& shifted, bool stemGridApproved, bool originalGridApproved);

/// Every such pair, by song. `measure` = how much later the stem's audio is, for
/// a pair without a stored offset; only asked when its beats are apart by more
/// than an audio delay can explain (a second or two of decoding each).
QList<ShiftedPair> findShiftedPairs(const QSqlDatabase& db,
        const QList<Pair>& pairs,
        const std::function<std::optional<double>(const Pair&)>& measure);

/// B3 first link (Andy 2026-12-06 SPEC 2-3): one pair's bank-1 merge.
struct HotcueLink {
    TrackId stem;
    TrackId original;
    QString label;
    QList<int> toStem;     // the original's slot wins (stem empty or different)
    QList<int> toOriginal; // empty on the original -> filled from the stem
    /// Stem cues the original's overwrote, with their slot (0-15) - for the report.
    QList<std::pair<int, stemoriginal::HotcueSlot>> lost;
    /// A lost stem cue was a checked one (not orange, not unchecked ◌) -> the
    /// stem goes into the review playlist.
    bool conflict = false;
    QString line; // for the preview list
};

/// Same cue on both halves = same type/label/colour, positions within this
/// (the codec delay is 24-120 ms; the merge doesn't know the exact offset).
constexpr double kLinkToleranceSeconds = 0.15;

/// The merge for one pair; nullopt when nothing has to change.
std::optional<HotcueLink> planHotcueLink(const stemoriginal::HotcueBank& original,
        const stemoriginal::HotcueBank& stem);

/// Bank 1 of every given track, read straight from the cues table (no track loads).
QHash<TrackId, stemoriginal::HotcueBank> loadHotcueBanks(const QSqlDatabase& db);

/// An analysis writes a cue by itself (the unchecked start marker on hotcue 1,
/// moving pads 1-7 up when needed). True when giving `indices` of `source` to
/// `target` would take a cue away that `target` has no other copy of afterwards.
/// `offsetSeconds` = how much later the target's audio is.
bool wouldLoseCue(const stemoriginal::HotcueBank& target,
        const stemoriginal::HotcueBank& source,
        const QList<int>& indices,
        double offsetSeconds);

/// Every pair that needs a change, with label/ids filled in, sorted by song.
QList<HotcueLink> planHotcueLinks(const QList<Pair>& pairs,
        const QHash<TrackId, stemoriginal::HotcueBank>& banks);

/// One cue as a line of text: "hotcue 3 at 0:51.620 loop 2.00 s colour #FF0000 \"label\"".
QString slotText(int slot, const stemoriginal::HotcueSlot& cue);

/// Human-readable list of every lost stem cue (slot, position, length, colour,
/// label) so Andy can put any of them back by hand.
QString hotcueLinkReport(const QList<HotcueLink>& links);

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
    /// `keepMatchingBeats` (CP225): a counterpart that already has this BPM keeps
    /// its beats, only the approval (and the key) go over.
    void follow(const TrackPointer& pSource,
            bool grid,
            bool key,
            bool approve,
            bool gridApproved,
            BeatsPointer pBeforeEdit,
            bool async,
            bool keepMatchingBeats = false);

    /// CP225: how much later the stem's audio of `pair` is, measured now and
    /// remembered (blocks for a second or two). nullopt = can't be measured.
    std::optional<double> measurePair(const Pair& pair);

    /// B3 first link: apply one planned merge now (lines the pair up first,
    /// decoding both files once if the offset isn't cached). false = couldn't.
    bool applyHotcueLink(const HotcueLink& link);

    /// B3: hotcue indices `indices` (0-15) of `pSource` onto its counterpart now.
    /// `fromAnalyzer`: not his edit - only when no cue of the counterpart gets lost.
    /// `quiet`: no deck notice when it worked (Ctrl+B does hundreds of songs).
    void shareHotcues(const TrackPointer& pSource,
            const QList<int>& indices,
            bool async,
            bool fromAnalyzer = false,
            bool quiet = false);

    /// CP237: the external drive may be back. Stems that missed something get it now,
    /// one after the other in the background.
    void catchUp();

  signals:
    /// One line for the deck notice (e.g. "Stem follows: 97.00 BPM - Artist - Title").
    void notice(const QString& text);
    /// CP225: hotcues of the other half are about to be written onto `pTarget`,
    /// and that's done now. Both on this thread, the change in between.
    void cuesAboutToArrive(const TrackPointer& pTarget);
    void cuesArrived(const TrackPointer& pTarget);

  private:
    struct Pending {
        TrackPointer pTrack;
        BeatsPointer pBeforeEdit;
        bool grid = false;
        bool key = false;
        bool beatsMoved = false; // not only the BPM: the beats go over in any case
    };
    struct Watched {
        TrackPointer pTrack;
        Snapshot snapshot;
        QMetaObject::Connection beats;
        QMetaObject::Connection key;
        stemoriginal::HotcueBank cues;
        QMetaObject::Connection cuesConnection;
    };
    struct PendingCues {
        TrackPointer pTrack;
        QList<int> indices;         // his own edits
        QList<int> analyzerIndices; // written by an analysis
    };

    void onChanged(TrackId id, bool fromAnalyzer);
    /// `analysed` = the hotcues right after an analysis wrote one (nullopt: his
    /// edit, read live) - so an edit he makes at the same time still counts as his.
    void onCuesChanged(TrackId id, const std::optional<stemoriginal::HotcueBank>& analysed);
    void flushPendingCues();
    /// Everything follow() does once it is known how the two halves line up.
    using ThenWithOffset = std::function<void(std::optional<double>)>;
    void followOnto(const TrackPointer& pSource,
            const TrackPointer& pTarget,
            const CatchUp& what,
            const std::function<void(const ThenWithOffset&)>& lineUp);
    /// The same for shareHotcues().
    void shareOnto(const TrackPointer& pSource,
            const TrackPointer& pTarget,
            const QList<int>& indices,
            std::optional<double> offset,
            bool fromAnalyzer,
            bool quiet);
    /// CP237: `pSource` has no other half within reach. Is it on the drive that's away?
    void rememberForLater(const TrackPointer& pSource, const CatchUp& what);
    /// CP237: his newest edit is the one on the stem, the original's older one is off.
    void dropFromCatchUp(TrackId originalId, bool grid, bool key, const QList<int>& hotcues);
    void catchUpNext();
    void say(const QString& text);
    /// The other half of `pSource` (loaded), or nullptr.
    TrackPointer counterpartOf(const TrackPointer& pSource) const;
    /// How much later `pTarget`'s audio is than `pSource`'s: cached, else
    /// measured (off the GUI thread when `async`), else from the two grids
    /// (`pSourceGrid` = the source's grid that still lines up with the target).
    /// nullopt = can't be lined up.
    void withOffset(const TrackPointer& pSource,
            const TrackPointer& pTarget,
            BeatsPointer pSourceGrid,
            bool async,
            const ThenWithOffset& then);
    void applyHotcues(const TrackPointer& pSource,
            const TrackPointer& pTarget,
            const QList<int>& indices,
            double offset,
            bool quiet = false);
    void schedule(const TrackPointer& pTrack, const Snapshot& before, bool grid, bool key);
    void flushPending();
    void approveBoth(const TrackPointer& pSource, const TrackPointer& pTarget);
    void apply(const TrackPointer& pSource,
            const TrackPointer& pTarget,
            bool grid,
            bool key,
            bool approve,
            bool gridApproved,
            std::optional<double> offset);

    QSqlDatabase m_db;
    QPointer<TrackCollectionManager> m_pTrackCollectionManager;
    QHash<QString, Watched> m_decks; // by deck group
    QHash<TrackId, Pending> m_pending;
    QHash<TrackId, PendingCues> m_pendingCues;
    QTimer* m_pDebounce;
    QTimer* m_pCueDebounce;
    QList<TrackId> m_catchUpQueue; // originals
    bool m_isCatchingUp = false;
    bool m_isQuiet = false; // one line for all of them instead of one each
    int m_numCaughtUp = 0;
    int m_numNotLinedUp = 0;
};

} // namespace mixxx::stempair
