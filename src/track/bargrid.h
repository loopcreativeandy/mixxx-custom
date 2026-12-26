#pragma once

#include <QColor>
#include <functional>
#include <QList>
#include <QSet>
#include <QString>
#include <optional>
#include <vector>

#include "audio/frame.h"
#include "track/beats.h"
#include "track/cue.h"
#include "util/color/rgbcolor.h"

/// andy-custom (IDEA-29/32/33): bar grid with ONEs (downbeats) on top of Mixxx's beats.
///
/// Mixxx's beats blob only knows beats. The ONEs live in our own table
/// (library/bargrid, `andy_bar_grid`) or come from flagged hotcues; this header
/// is the pure logic: which ONEs a track effectively has and how every beat
/// counts 1-2-3-4 from them. Nothing here touches the database.
///
/// Counting rule (Andy 2026-12-05): each ONE snaps to the nearest beat; from a
/// ONE the beats count 1-2-3-4-1-2-... until the next ONE, which restarts the
/// count (that is how a 2-beat bar is expressed). Before the first ONE the
/// count runs backwards from it.
namespace mixxx::bargrid {

constexpr int kBeatsPerBar = 4;
/// andy-custom (Andy): every ONE starts a 4-bar PHRASE; the
/// waveform draws the phrase ONEs brightest, the bar ONEs in between, then beats.
constexpr int kBarsPerPhrase = 4;
constexpr int kBeatsPerPhrase = kBeatsPerBar * kBarsPerPhrase;

enum class Mode : int {
    Bars = 0,   // 4/4 with ONEs
    NoOnes = 1, // "Not 4/4": plain grid, no ONEs
};

/// Flagged hotcues (CP142 anti-loop style): the label starts with a symbol,
/// the cue stays a plain Mixxx cue (no schema change, official Mixxx just
/// shows the label).
enum class MarkerKind {
    None,
    One,
    KeyChange,
    TempoChange,
    // andy-custom A4 (Andy 2026-12-07): song-structure marker types.
    Start,      // song start / past the intro (blue like ❶ since IDEA-39, S)
    Chorus,     // chorus (yellow, C)
    Phrase,     // phrase / verse (blue, P)
    Drop,       // drop (pink, D)
    VocalStart, // vocals start (purple, V)
    Alert,      // generic "something weird here" (red, W)
    // Energy markers (Andy 2026-12-09): good mix points.
    EnergyUp,   // energy goes up: bring THIS song in here (green, arrow up)
    EnergyDown, // energy goes down: mix into the next song from here (blue, arrow right)
    /// Not a type: "this cue is NOT a phrase marker" (N). Every song-structure
    /// type (Start, Chorus, ONE, Drop, Voice, Up, Down) is a phrase ONE by
    /// default; with this mark it stays where it is, never turns red and does
    /// not restart the phrase count. A downbeat (↓) can still be added.
    NoPhrase,
};
/// Number of MarkerKind values without None (menu buttons, loops over all kinds).
constexpr int kMarkerKindCount = 12;

// CP192 (Andy): the downbeat (MarkerKind::One, "Downbeat")
// shows an arrow down, the ONE (MarkerKind::Phrase, start of a phrase) the ❶.
// Until CP191 ❶ was the downbeat and Ⓟ the phrase - Store migrates old labels
// once (migrateMarkerSymbols, flag in andy_migrations).
inline const QString kOneMarker = QString::fromUtf8("\xE2\x86\x93");            // U+2193 ↓
inline const QString kKeyChangeMarker = QString::fromUtf8("\xF0\x9F\x94\x91");  // U+1F511 🔑
inline const QString kTempoChangeMarker = QString::fromUtf8("\xE2\x8F\xB1");    // U+23F1 ⏱
// andy-custom A4: circled letters - a plain letter would clash with labels like
// "sync"/"skip64"; these are in DejaVu / Segoe UI Symbol (waveform label fonts).
inline const QString kStartMarker = QString::fromUtf8("\xE2\x93\x88");      // U+24C8 Ⓢ
inline const QString kChorusMarker = QString::fromUtf8("\xE2\x92\xB8");     // U+24B8 Ⓒ
inline const QString kPhraseMarker = QString::fromUtf8("\xE2\x9D\xB6");     // U+2776 ❶
inline const QString kDropMarker = QString::fromUtf8("\xE2\x92\xB9");       // U+24B9 Ⓓ
inline const QString kVocalStartMarker = QString::fromUtf8("\xE2\x93\x8B"); // U+24CB Ⓥ
inline const QString kAlertMarker = QString::fromUtf8("\xE2\x9A\xA0");      // U+26A0 ⚠
inline const QString kEnergyUpMarker = QString::fromUtf8("\xE2\x86\x97");   // U+2197 ↗
inline const QString kEnergyDownMarker = QString::fromUtf8("\xE2\x86\x98"); // U+2198 ↘
inline const QString kNoPhraseMarker = QString::fromUtf8("\xE2\x8A\x98");   // U+2298 ⊘
/// Red = warning: 🔑 / ⏱ / ⚠ markers and a ❶ that is off the count (A3).
inline constexpr mixxx::RgbColor kMarkerColor = mixxx::RgbColor(0xC50A08);
// andy-custom A4 colours (Andy).
inline constexpr mixxx::RgbColor kOneColor = mixxx::RgbColor(0x42D4F4);       // cyan
inline constexpr mixxx::RgbColor kStartChorusColor = mixxx::RgbColor(0xF8D200); // yellow (chorus)
// Energy markers (Andy 2026-12-09): the ONE / Start went from blue to Mixxx
// pink, the drop took the vocal purple, blue now means energy down ("out").
inline constexpr mixxx::RgbColor kPhraseColor = mixxx::RgbColor(0xFCA6D7);    // pink
inline constexpr mixxx::RgbColor kEnergyDownColor = mixxx::RgbColor(0x0044FF); // blue
inline constexpr mixxx::RgbColor kEnergyUpColor = mixxx::RgbColor(0x32BE44);  // green
/// IDEA-39 (Andy 2026-12-09): the Start marker has the ❶ ONE colour — both
/// are phrase starts; only the chorus stays yellow.
inline constexpr mixxx::RgbColor kStartColor = kPhraseColor;
inline constexpr mixxx::RgbColor kVocalStartColor = mixxx::RgbColor(0xAF00CC); // purple
inline constexpr mixxx::RgbColor kDropColor = kVocalStartColor;
inline constexpr mixxx::RgbColor kSafeLoopColor = mixxx::RgbColor(0x32BE44);  // green loop
inline constexpr mixxx::RgbColor kOtherLoopColor = mixxx::RgbColor(0xF2F2FF); // white loop
inline constexpr mixxx::RgbColor kNoTypeColor = mixxx::RgbColor(0xFF8000);    // orange cue

/// IDEA-39 Tagging mode (Andy 2026-12-09): the type a NEW plain
/// hotcue gets from its pad. 0-based index: pad 1 = Start, pads 2–3 = ONE
/// (intro), 4–6 = Chorus, 7–8 = ONE (outro); pads 9–16 = None (auto markers).
MarkerKind taggingPadKind(int hotcueIndex);
/// IDEA-39: loops on pads 1–8 are approved (green safe) loops in Tagging mode.
bool taggingPadSafeLoop(int hotcueIndex);

/// The colour a hotcue of `kind` gets (None → invalid/nullopt).
std::optional<mixxx::RgbColor> markerColor(MarkerKind kind);
/// Short name for menus / toasts ("ONE", "Chorus", ...). Empty for None.
QString markerName(MarkerKind kind);
/// A4 type window: the kind for a typed letter (1/P ↓ ↑ → C S D V N K T W -
/// M1, case-insensitive; Qt::Key values). None = not a type key.
MarkerKind markerKindForKey(int qtKey);
/// The type keys as shown in the type window prompts.
QString typeKeyHint();

/// N4 (Andy): a hotcue can carry SEVERAL types — its label
/// starts with their symbols ("❶Ⓒ⏱ sync"). markerKindsOf() = all of them in
/// priority order; markerKindOf() = the most important one (the cue's colour):
/// red (⚠ 🔑 ⏱) > drop > chorus > energy up/down > voice > start > ONE >
/// downbeat (Andy 2026-12-09: voice beats the phrase colour).
QList<MarkerKind> markerKindsOf(const QString& label);
MarkerKind markerKindOf(const QString& label);
/// Does the label carry `kind` (any position)? ONE semantics use this.
bool hasMarkerKind(const QString& label, MarkerKind kind);
/// CP190 (Andy 2026-12-08) grid hierarchy: phrase ⊂ downbeat.
/// Energy markers (Andy 2026-12-09): EVERY song-structure kind (❶ Ⓒ Ⓢ Ⓓ Ⓥ ↗ ↘)
/// is phrase-level by default - it marks the ONE of a phrase AND of a bar -
/// unless the cue also carries ⊘ (NoPhrase, see marksPhrase()).
bool isPhraseKind(MarkerKind kind);
/// ONE-level kind: ↓ or a phrase-level kind.
bool isOneKind(MarkerKind kind);
/// The label marks a phrase ONE: a phrase-level kind and no ⊘.
bool marksPhrase(const QString& label);
/// The label marks a bar ONE: marksPhrase() or a ↓ downbeat (also with ⊘).
bool marksOne(const QString& label);
/// Energy markers one-off: the colour a typed cue gets under the new colours /
/// priority, when its current colour is exactly what the OLD rules gave it
/// (blue ❶/Ⓢ, yellow Ⓢ, pink Ⓓ, ❶Ⓥ blue...). nullopt = leave it (red, his own
/// colour, untyped, already right).
std::optional<mixxx::RgbColor> recolouredMarker(const QString& label, mixxx::RgbColor color);
/// The tempo/key-change kind a cue carries (🔑 before ⏱), else markerKindOf().
MarkerKind changeKindOf(const QString& label);
QString markerOf(MarkerKind kind);
/// CP192 one-off: a label written before CP192 with the new symbols - in the
/// leading marker run (after an optional ◌) old ❶ (downbeat) → ↓ and old Ⓟ
/// (phrase) → ❶; everything else unchanged.
QString migratedMarkerLabel(const QString& label);
/// The label without its marker symbol (what the user edits).
QString plainLabel(const QString& label);
/// `plain` with the marker of `kind` in front (None → plain).
QString markedLabel(MarkerKind kind, const QString& plain);
/// `plain` with every kind's symbol in front, in priority order.
QString markedLabel(const QList<MarkerKind>& kinds, const QString& plain);
/// N4: adds `kind` to the cue's types or, when it has it, removes it. Colour =
/// the most important remaining type (`unflaggedColor` when none is left).
/// Returns false for loops / main cue etc.
bool toggleMarker(Cue* pCue, MarkerKind kind, mixxx::RgbColor unflaggedColor);
/// Flags a plain hotcue as a marker (label symbol + the kind's colour, A4) or
/// removes the flag (kind None). Returns false (and changes nothing) for loops /
/// main cue etc. `unflaggedColor` = the colour an un-flagged cue gets back when
/// it still has its marker colour.
bool setMarker(Cue* pCue, MarkerKind kind, mixxx::RgbColor unflaggedColor);

// ---- A4 step 4: "unchecked" plain cues (Andy: faded = unchecked).
// Storage = a label mark (builder's call, spec §5): it travels with the cue
// (stem import, B3, DB backup), needs no table and shows in official Mixxx
// as a plain symbol. Typed cues are checked by definition; a new plain
// hotcue starts unchecked until Enter in the type window / a type is set.
inline const QString kUncheckedMark = QString::fromUtf8("\xE2\x97\x8C"); // U+25CC ◌

/// True for a plain hotcue (no type) whose label carries the unchecked mark.
bool isUnchecked(const Cue& cue);
/// `label` with / without the unchecked mark in front (kept labels: "◌ sync").
QString uncheckedLabel(const QString& label);
QString withoutUncheckedMark(const QString& label);
/// Marks a plain no-type hotcue (un)checked. False for loops / typed cues / no change.
bool setUnchecked(Cue* pCue, bool unchecked);
/// The faded look of an unchecked cue (rendering only; the stored colour stays).
/// `keep` = share of the colour mixed into `base` (also the anti-loop "off" tint).
QColor fadedColor(const QColor& color,
        float keep = 0.45f,
        const QColor& base = QColor(0x2A, 0x2A, 0x2A));
/// What waveform / overview / on-screen pads draw for `cue`.
QColor displayColor(const Cue& cue);

// ---- AUTO MARKERS (CP181, Andy, AUTO_MARKERS_HANDOVER.md §6).
// The box suggests rough tempo-change (later key-change) positions; Ctrl+B places
// them as typed AND unchecked hotcues ("◌ ⏱ 123>102", faded) — Andy confirms with
// ✓ / a type, or deletes them. Each suggestion is placed at most once ever
// (own table andy_auto_marker_placed), so a deleted one never comes back.
/// N3 (Andy): auto markers go to bank 2 — pad 9 (0-based slot 8)…
constexpr int kAutoMarkerFirstSlot = 8;
/// …up to pad 16 (the two 8-pad banks he can see / press)…
constexpr int kAutoMarkerSlotCount = 16;
/// …and only when 9–16 are full, the free pads 5–8 (slot 4 up to firstSlot-1),
/// with a warning in the sync summary. Pads 1–4 stay his.
constexpr int kAutoMarkerFallbackSlot = 4;
/// An existing same-kind marker this close (checked or not) = already marked.
constexpr double kAutoMarkerNearSeconds = 15.0;
/// CP233: the box's chorus positions are recalculated now and then. A new one this
/// close to one that was placed before is the same chorus, so a deleted marker
/// doesn't come back a beat further on.
constexpr double kSameChorusSeconds = 4.0;

struct AutoMarkerSuggestion {
    MarkerKind kind = MarkerKind::None;
    double seconds = 0;
    QString detail; ///< "123>102" (tempo) / "+2" (key) — shown after the symbol
};

struct ExistingHotcue {
    int slot = -1; ///< 0-based hotcue index
    MarkerKind kind = MarkerKind::None;
    double seconds = 0;
    bool chorus = false; ///< carries the chorus type, also next to other types
};

struct AutoMarkerPlacement {
    int slot = -1;        ///< 0-based hotcue index (free, ≥ firstSlot)
    double seconds = 0;   ///< snapped position
    QString label;        ///< autoMarkerLabel()
    AutoMarkerSuggestion suggestion; ///< as the box sent it (key for "placed")
};

struct AutoMarkerPlan {
    QList<AutoMarkerPlacement> placements;
    int alreadyMarked = 0; ///< a same-kind marker within ±15 s exists
    int alreadyPlaced = 0; ///< placed before (confirmed, kept or deleted)
    int noFreePad = 0;     ///< every pad from firstSlot to the last is taken
    int fallback = 0;      ///< placed on pads 5–8 because 9–16 were full (warn)
};

/// "◌ ⏱ 123>102": the kind's symbol + detail, behind the unchecked mark.
QString autoMarkerLabel(MarkerKind kind, const QString& detail);
/// The box's word for a marker ("tempo", "key", "chorus"). None = this version
/// doesn't know it: leave it out.
MarkerKind autoMarkerKindOf(const QString& boxKind);
/// Stable key of a suggestion for andy_auto_marker_placed ("tempo:18").
QString autoMarkerKey(const AutoMarkerSuggestion& suggestion);
/// Pure planner: which suggestions become which hotcue. `snap` maps seconds to
/// the nearest beat (identity if no grid). Never touches a taken slot.
/// Choruses (CP233) never use the fallback pads 5–8, those are for his loops:
/// they go on past pad 16 instead.
AutoMarkerPlan planAutoMarkers(const QList<AutoMarkerSuggestion>& suggestions,
        const QList<ExistingHotcue>& existing,
        const QSet<QString>& placedKeys,
        const std::function<double(double)>& snap,
        int firstSlot = kAutoMarkerFirstSlot,
        int slotCount = kAutoMarkerSlotCount,
        int fallbackSlot = kAutoMarkerFallbackSlot);
/// N3 one-off: where an auto marker on pad 5–8 moves — the first slot from
/// `firstSlot` up that is free in every `taken` set (both files of a stem pair).
/// -1 = none free.
int firstFreeSlot(const QList<QSet<int>>& taken,
        int firstSlot = kAutoMarkerFirstSlot,
        int slotCount = kAutoMarkerSlotCount);
/// N3 one-off: is this hotcue one Ctrl+B placed (checked or not)? Same kind as
/// a placed key ("tempo:18") within ±3 s of its second (it was beat-snapped).
bool isPlacedAutoMarker(MarkerKind kind, double seconds, const QSet<QString>& placedKeys);
/// Parses the box's "18:123>102;112:107>78" (tempo_points.csv `points`).
QList<AutoMarkerSuggestion> parseTempoPoints(const QString& points);

// ---- A4 step 5: one-off conversion of his old colour habits (spec §4).
// Until now his colours meant CHECKED STATUS: cyan = the ONE inside a loop,
// yellow = marker checked, orange = random/unchecked cue, green/white loops.
enum class CueConversion {
    Nothing,        ///< already typed / unchecked, a loop, or not a hotcue
    ToOne,          ///< cyan plain cue → ↓ downbeat (MarkerKind::One)
    ToChecked,      ///< yellow plain cue → no type, checked = full orange
    ToKeyChange,    ///< label "keychange" → 🔑 (only when offered + accepted)
    LeftAlone,      ///< any other colour: listed in the preview, unchanged
};
inline constexpr mixxx::RgbColor kOldYellowColor = mixxx::RgbColor(0xF8D200);
CueConversion planCueConversion(mixxx::CueType type,
        mixxx::RgbColor color,
        const QString& label,
        bool keyChangeLabels);
/// Applies a planned conversion (re-checks the cue). True when it changed.
bool applyCueConversion(Cue* pCue, CueConversion conversion);

/// A4 type window: what a key did to the hotcue that was just set.
enum class TypeKeyResult {
    NotHandled, ///< not a type key for this cue: the window closes, the key goes on
    Typed,      ///< letter: the cue got that marker type too (symbol + colour)
    Removed,    ///< N4: letter of a type it already had: that type is gone
    SafeLoop,   ///< Enter on a loop: green = checked, usable loop
    Checked,    ///< Enter on a plain cue: checked as it is (no type needed)
};
/// Applies a type-window key to `pCue` (no modifiers: the caller filters).
/// Letters only type plain hotcues; Enter/Return marks loops safe / cues checked.
/// IDEA-39: `replaceTypes` = the cue's types came from its pad (Tagging mode) —
/// a letter REPLACES them (pad 5 Ⓒ + 1 → ONE only) instead of adding (N4).
TypeKeyResult applyTypeKey(Cue* pCue,
        int qtKey,
        mixxx::RgbColor unflaggedColor,
        bool replaceTypes = false);

/// A4 "loop with a ONE inside": where the loop's pad starts. Inside
/// [loop start, loop end): the earliest phrase-level marker (ONE / chorus /
/// start), else the earliest downbeat marker (M1), else the loop start. Unchecked
/// markers (◌) don't count, like everywhere else (IDEA-43). Not a
/// loop (or no valid range) → the cue's own position.
audio::FramePos loopEntryPosition(const Cue& loop, const QList<CuePointer>& cues);

/// One row of `andy_bar_grid` (see library/bargrid/bargridstore.h).
struct Row {
    Mode mode = Mode::Bars;
    QList<double> ones; // frame positions
    bool onesSoft = false; // ones are assumed (first cue), not set by Andy
    bool approved = false;
    QString gridSig; // fingerprint at approval
};

/// Comment tokens (comma separated) that mean "not 4/4": Waltz, Waltzy, 🦞beatWaltz.
bool hasNoOnesTag(const QString& comment);

enum class Source {
    None,      // mode NoOnes or no beats: no ONEs
    Explicit,  // table ONEs and/or ONE-marker hotcues
    Hotcue1,   // default: hotcue 1 (assumed)
    Soft,      // default: stored soft ONE (first cue he set; assumed)
    FirstBeat, // fallback: grid's first marker (assumed)
};

struct Resolved {
    Mode mode = Mode::Bars;
    bool modeFromTag = false; // NoOnes because of a Waltz tag (no row says so)
    Source source = Source::None;
    QList<audio::FramePos> ones;
    /// CP190: phrase starts (Ⓟ Ⓒ Ⓢ hotcues), also in `ones`. Empty = phrases
    /// counted from the first ONE.
    QList<audio::FramePos> phraseOnes;
    bool assumed() const {
        return source == Source::Hotcue1 || source == Source::Soft ||
                source == Source::FirstBeat;
    }
};

/// The effective ONEs of a track. pRow = its table row (nullptr = none).
/// Mode 0: table ONEs (not soft) + ONE-marker hotcues; none → hotcue 1 (unflagged);
/// none → stored soft ONEs; none → the grid's first marker. Mode: the row's mode,
/// or without a row NoOnes when the comment carries a waltz tag.
Resolved resolve(const Row* pRow,
        const QList<CuePointer>& cues,
        const QString& comment,
        const BeatsPointer& pBeats);

/// Index of the beat nearest to `position`, counted from the grid's first marker
/// (iterator distance: exact for beat maps too).
long long beatIndexOf(const Beats& beats, audio::FramePos position);

/// 1-2-3-4 counting over beat indices.
class BarCounter {
  public:
    struct Pos {
        int beatInBar = -1; // 0 = the ONE, 1..3; -1 = no bars
        long long bar = 0;  // bar number relative to the governing ONE (negative before the first)
        int barInPhrase = 0; // 0..3: bar within the 4-bar phrase (CP190)
        bool isOne() const {
            return beatInBar == 0;
        }
        /// The ONE of a 4-bar phrase. CP190 (Andy): phrases are
        /// counted in bars from the governing PHRASE marker (Ⓟ Ⓒ Ⓢ; before the
        /// first one backwards; none = from the first ONE). A plain ❶ restarts
        /// the BAR count only - the phrase count runs on through it.
        bool isPhraseOne() const {
            return isOne() && barInPhrase == 0;
        }
    };

    BarCounter() = default;
    /// Sorted + de-duplicated here. `phraseBeatIndices` = phrase starts (are
    /// added to the ONEs too); empty = phrases counted from the first ONE.
    explicit BarCounter(std::vector<long long> oneBeatIndices,
            std::vector<long long> phraseBeatIndices = {});
    static BarCounter fromResolved(const Beats& beats, const Resolved& resolved);

    bool isEmpty() const {
        return m_ones.empty();
    }
    Pos at(long long beatIndex) const;
    /// Two consecutive ONEs whose distance is not a multiple of four beats.
    bool isIrregular() const;
    /// The phrase count breaks somewhere: two consecutive phrase markers that
    /// are not a whole number of phrases (4 bars) apart. Implied by isIrregular()
    /// (a broken bar breaks the phrase too).
    bool isPhraseIrregular() const;
    /// The ONE at `beatIndex` restarts the count: it is NOT a multiple of four
    /// beats after the previous ONE. False for the first ONE and for non-ONEs.
    bool restartsCount(long long beatIndex) const;
    /// The PHRASE marker at `beatIndex` breaks the phrase count: it restarts the
    /// bar count, or it is not a whole number of phrases (4 bars) after the
    /// previous phrase marker. False for the first phrase marker and non-markers.
    bool breaksPhrase(long long beatIndex) const;
    const std::vector<long long>& ones() const {
        return m_ones;
    }
    const std::vector<long long>& phraseOnes() const {
        return m_phrases;
    }

  private:
    /// Bar number of beat `beatIndex` counted over all ONEs (bar 0 = the first
    /// ONE; each ONE starts a new bar, a shortened bar before it counts as one).
    long long barOrdinal(long long beatIndex, Pos* pPos) const;

    std::vector<long long> m_ones;
    std::vector<long long> m_ordinals; // barOrdinal of each ONE
    std::vector<long long> m_phrases;  // phrase-marker beat indices (sorted)
    std::vector<long long> m_phraseOrdinals;
};

// ---- step 3 (IDEA-29): how the ONEs get set. Pure row edits; the Store
// applies them (library/bargrid/bargridstore.h). nullopt = nothing to change.

/// Quick way 1: a cue was just set at `position` (main cue or a hotcue). If the
/// track has no ONE yet besides the grid's first beat (source FirstBeat), the
/// cue becomes a SOFT ONE (assumed, not approved). `resolved` = after the cue was set.
std::optional<Row> rowAfterCueSet(const Row* pRow,
        const Resolved& resolved,
        audio::FramePos position);

/// IDEA-43 (Andy 2026-12-16): hotcue 1 moved to pad 2 to make room for the
/// song-start marker - the ONE it gave stays where it was, as a soft ONE
/// (assumed; the approval fingerprint only sees beat indices, so an approved
/// grid stays approved). nullopt when the row has explicit ONEs (they win
/// anyway) or already has exactly this soft ONE. Mode is kept.
std::optional<Row> rowWithSoftOne(const Row* pRow, audio::FramePos position);

/// Quick way 2: "align beat grid here" (beats_translate_curpos) at `position`.
/// Without explicit ONEs the aligned beat becomes the ONE (explicit, not approved;
/// replaces a soft ONE and beats the hotcue-1 default). Explicit ONEs are kept as
/// they are. Mode NoOnes: nothing.
std::optional<Row> rowAfterGridAligned(const Row* pRow,
        const Resolved& resolved,
        audio::FramePos position);

/// Waveform "Set the ONE here": the beat nearest `position` becomes an explicit
/// ONE. The first explicit ONE keeps an assumed hotcue-1 / soft ONE as explicit
/// too, so setting a second ONE mid-song doesn't drop the first one. Switches a
/// NoOnes track back to bars. Unapproves nothing by itself (the fingerprint does).
Row rowWithOneSet(const Row* pRow,
        const Resolved& resolved,
        const Beats& beats,
        audio::FramePos position);

/// Waveform "Remove this ONE": drops the explicit table ONE on the beat nearest
/// `position`. nullopt when there is none there (ONE-marker hotcues are removed
/// via their cue, defaults can't be removed).
std::optional<Row> rowWithOneRemoved(const Row* pRow,
        const Beats& beats,
        audio::FramePos position);

/// Grid-marker hotcue colours (Andy 2026-12-06; CP190
/// Andy): a ❶ is red only when it is off the BAR count
/// (restartsCount); a phrase-level marker (Ⓟ Ⓒ Ⓢ = its colour) is red when it
/// breaks the phrase count (breaksPhrase). Else ❶ → `normalColor(hotcueIndex)`
/// (A4: cyan kOneColor; a red one turns back to it; any other colour is kept). 🔑/⏱ markers are not touched (always red). Returns how
/// many cues changed.
int applyOneMarkerColours(const QList<CuePointer>& cues,
        const Beats& beats,
        const BarCounter& counter,
        const std::function<mixxx::RgbColor(int hotcueIndex)>& normalColor);

/// andy-custom (Andy): frame positions of every bar ONE
/// and every phrase ONE of a track (from frame 0 up to `endPosition`), sorted.
/// The preview beat click uses them to tick differently on the ONEs; the engine
/// thread gets this snapshot instead of the Store/BarCounter.
struct OnePositions {
    std::vector<double> bars;    // bar ONEs that are not a phrase start
    std::vector<double> phrases; // phrase ONEs (every 4th bar from a ONE)
};
OnePositions onePositions(const Beats& beats,
        const BarCounter& counter,
        audio::FramePos endPosition);

/// True when the beat nearest `position` is a ONE in `counter`.
bool isOneAt(const Beats& beats, const BarCounter& counter, audio::FramePos position);

/// Beats menu "Not 4/4 (no ONEs)": the row with mode `noOnes`. Keeps the ONEs
/// (switching back restores them).
Row rowWithMode(const Row* pRow, Mode mode);

// ---- step 4 (IDEA-29): grid approval (one level: BPM + grid + ONEs).

/// The row after "Approve grid" / Ctrl+Shift+K: approved with the CURRENT
/// fingerprint `sig` and the mode the track resolves to now (a Waltz-tag song
/// gets mode NoOnes written, so approving doesn't turn it into 4/4). Assumed ONEs
/// stay assumed - the fingerprint holds their beat indices, so moving hotcue 1
/// later unapproves by itself. nullopt without beats (empty sig).
/// `irregular` (step 5) is kept as a "|irregular" suffix on the stored sig, so the
/// library can tint an approved-but-irregular grid orange without loading the track.
std::optional<Row> rowApproved(const Row* pRow,
        const Resolved& resolved,
        const QString& sig,
        bool irregular = false);
/// The fingerprint part of a stored grid_sig (without the "|irregular" suffix).
QString sigBase(const QString& storedSig);
/// True when the stored grid_sig says the approved ONEs were irregular.
bool sigIrregular(const QString& storedSig);
/// "Remove grid approval": nullopt when there is nothing approved.
std::optional<Row> rowApprovalRemoved(const Row* pRow);

/// Fingerprint of the grid + its ONEs: beat markers, last marker + BPM, mode and the
/// ONE beat indices. Stored at approval; any later change → no longer approved.
QString fingerprint(const Beats& beats, const Resolved& resolved, const BarCounter& counter);

// ---- step 5 (IDEA-32): warnings + the tint of the BPM / Key cells.

/// Comment tokens for a key change: `🦞keychange…` (keychange.py, e.g. 🦞keychange+1+1)
/// and Andy's hand tags `Keychange!` / `keychange±N` (case-insensitive).
bool hasKeyChangeTag(const QString& comment);
/// Comment tokens for a tempo change: `🦞tempochange…` (music-tools, planned) and a
/// hand `tempochange…` token.
bool hasTempoChangeTag(const QString& comment);

struct Warnings {
    bool keyChangeTag = false;
    QList<double> keyChangeSeconds;   // key-change marker hotcues
    bool tempoChangeTag = false;
    QList<double> tempoChangeSeconds; // tempo-change marker hotcues
    bool gridApproved = false;
    bool irregular = false; // ONEs break the 4-pattern
    bool keyChange() const {
        return keyChangeTag || !keyChangeSeconds.isEmpty();
    }
    bool tempoChange() const {
        return tempoChangeTag || !tempoChangeSeconds.isEmpty();
    }
};

/// Cell background (Andy 2026-12-05 SPEC 7). Precedence on the BPM cell:
/// Warning (tempo change, dark muted red) > Irregular (approved, irregular ONEs,
/// slight orange) > Approved (approved grid, slight blue). Key cell: Warning only.
enum class Tint : int {
    None = 0,
    Approved = 1,
    Irregular = 2,
    Warning = 3,
};
Tint bpmTint(const Warnings& warnings);
Tint keyTint(const Warnings& warnings);
/// Semi-transparent, so it reads on dark and light library colours. Invalid for None.
QColor tintColor(Tint tint);
/// Tooltip lines (empty when there is nothing to say).
QString bpmTooltip(const Warnings& warnings);
QString keyTooltip(const Warnings& warnings);

/// Marker hotcues of `cues` into `warnings` (positions in seconds; sampleRate <= 0 → 0 s).
void addMarkerWarnings(Warnings* pWarnings, const QList<CuePointer>& cues, double sampleRate);

// ---- step 6 (IDEA-29 SPEC 8): smart-playlist rules, search syntax `bars:<rule>`.

enum class PlaylistRule {
    KeyChangeNoMarker,   ///< bars:keytodo     key-change tag, no 🔑 marker hotcue yet (to-do)
    KeyChangeMarker,     ///< bars:keymarker   a 🔑 key-change marker hotcue is set
    TempoChangeNoMarker, ///< bars:tempotodo   tempo-change tag, no ⏱ marker hotcue yet (to-do)
    TempoChangeMarker,   ///< bars:tempomarker a ⏱ tempo-change marker hotcue is set
    ApprovedOnes,        ///< bars:approved    approved grid with ONEs (4/4, not "Not 4/4")
};
/// Returns false (and leaves *pRule untouched) for an unknown argument.
bool parsePlaylistRule(const QString& argument, PlaylistRule* pRule);
/// `withOnes` = the track is in 4/4 mode (has ONEs), not "Not 4/4".
bool matchesPlaylistRule(PlaylistRule rule, const Warnings& warnings, bool withOnes);

} // namespace mixxx::bargrid
