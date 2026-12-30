#pragma once

#include <QHash>
#include <QList>
#include <QString>
#include <array>
#include <optional>

#include "track/beats.h"
#include "track/cueinfo.h"
#include "track/track_decl.h"
#include "track/trackid.h"

class QSqlDatabase;
class Track;

/// Andy's stem workflow (andy-custom): every stem file in the library is
/// generated from an ordinary track file that is also in the library, so the
/// two share artist/title and file base name and differ only by the
/// ".stem.<ext>" suffix. Mixxx treats them as two unrelated tracks, which means
/// hot cues, loops, beat grid and BPM have to be maintained twice.
///
/// These helpers find the non-stem "original" of a stem track and copy that
/// track's DJ state onto the stem track.
namespace mixxx {
namespace stemoriginal {

/// Cheap suffix check, mirrors StemInfoImporter's preferred stem extensions
/// (and the row tint in BaseTrackTableModel).
bool isStemFileLocation(const QString& location);

/// File name of a stem track with the ".stem.<ext>" suffix removed, e.g.
/// "/music/stems/Artist - Title.stem.m4a" -> "Artist - Title".
/// Returns an empty string if the location is not a stem file.
QString stemBaseName(const QString& location);

/// Which half of a stem/non-stem pair to look for.
enum class Counterpart {
    /// The ordinary track a stem file was generated from.
    Original,
    /// The stem file that was generated from an ordinary track.
    Stem,
};

/// Look up the other half of a stem/non-stem pair.
///
/// Matches on the file base name first (the reliable signal: the stem
/// extractor keeps the name), then falls back to an exact artist+title match.
/// The result is always of the requested kind, and never the track that was
/// passed in. If several candidates match, one that already has a beat grid
/// wins.
///
/// Returns an invalid TrackId if nothing was found, or if `track` is already
/// of the requested kind.
TrackId findCounterpartTrackId(
        const QSqlDatabase& database,
        const Track& track,
        Counterpart counterpart);

/// CP237: the stem of `original` that is hidden because the external drive isn't in use.
TrackId findStemOnAbsentDrive(const QSqlDatabase& database, const Track& original);

/// Look up the library track that a stem track was generated from.
/// Shorthand for `findCounterpartTrackId(..., Counterpart::Original)`.
TrackId findOriginalTrackId(
        const QSqlDatabase& database,
        const Track& stemTrack);

/// CP248: the original of every stem in the library in one go (stem -> original), same
/// rules as findOriginalTrackId(). Stems without an original are not in it.
QHash<TrackId, TrackId> findOriginalsOfAllStems(const QSqlDatabase& database);

/// True if the track carries cue data that a copy would destroy, i.e. hot
/// cues, saved loops or jumps. Analyzer-generated cues (main cue, intro/outro,
/// N60dBSound) do not count - they are recreated on the next analysis.
bool hasUserCueData(const Track& track);

/// Length of one beat in seconds around `timeSeconds`, or 0.0 if `beats` has
/// no usable beat there.
double beatPeriodSecondsAt(const Beats& beats, double timeSeconds);

/// True if `sourceBeats` and `targetBeats` describe the same tempo around
/// `timeSeconds`, allowing for the analyzer's usual whole-number confusion
/// (one grid at double, triple or quadruple the other's tempo).
bool tempoIsCompatible(
        const Beats& sourceBeats,
        const Beats& targetBeats,
        double timeSeconds);

/// How much later the beat around `timeSeconds` occurs in `targetBeats` than
/// in `sourceBeats`, in seconds. This is the time offset between the audio of
/// the two files: a stem file is re-encoded from its original and picks up a
/// codec delay of some tens of milliseconds on the way, which shifts every
/// musical event - and with it the analyzed beat grid.
///
/// The result is the difference between the closest beat of each grid and is
/// therefore never larger than half a beat: the assumption is that the two
/// files are the same recording and drifted only slightly apart, not that they
/// are offset by a whole beat or more.
///
/// Returns nullopt if either grid has no beat near that position, or if a
/// sample rate is missing.
std::optional<double> beatGridTimeOffsetSeconds(
        const Beats& sourceBeats,
        const Beats& targetBeats,
        double timeSeconds);

/// Cue corrections outside this range cannot be explained by the stem file's
/// codec delay.
///
/// A stem file is re-encoded from its original and picks up a delay on the way,
/// so its audio is always *later* than the original's - the extractor pads
/// silence at the front, it never removes audio. The correction is therefore
/// always a small positive shift, in practice 50 to 100 ms. A negative one, or
/// one far past that band, means the two grids were matched on the wrong beat
/// or the stem's grid is simply wrong.
constexpr double kMinPlausibleShiftMillis = 0.0;
constexpr double kMaxPlausibleShiftMillis = 120.0;

/// True if `shiftMillis` (an ImportResult::alignmentShiftMillis) is outside the
/// band a codec delay can produce, i.e. the stem track's beat grid should be
/// checked by hand. Only meaningful when the cues were actually aligned.
bool isImplausibleAlignmentShift(double shiftMillis);

struct ImportResult {
    int cuesCopied = 0;
    /// True if the imported cue positions and beat grid were shifted by the
    /// offset measured between the two files' audio. This is the reliable path:
    /// the original's grid is taken over, moved by that offset, and nothing
    /// depends on the stem's own analysis.
    bool alignedToAudio = false;
    bool beatsCopied = false;
    bool bpmCopied = false;
    bool keyCopied = false;
    /// True if the target's own beat grid was used to correct the imported cue
    /// positions for the codec delay of the stem file. The target's grid is
    /// then kept instead of being overwritten with the source's.
    bool alignedToTargetGrid = false;
    /// True if the target has no beat grid of its own (or one at an unrelated
    /// tempo), so the cue positions could not be corrected and the source's
    /// grid was copied verbatim.
    bool alignmentUnavailable = false;
    /// Median time correction that was applied to the imported cue positions.
    /// Only meaningful if `alignedToAudio` or `alignedToTargetGrid` is true.
    double alignmentShiftMillis = 0.0;
    /// The BPM the target now runs at after adopting the source's tempo, or
    /// 0.0 if no tempo was adopted. Only set when the target kept its own beat
    /// grid, i.e. together with `alignedToTargetGrid`.
    double bpmAdopted = 0.0;
};

/// Copy cue points, beat grid/BPM, key and the descriptive metadata from
/// `source` onto `target`, replacing whatever `target` had. Sample rate
/// differences between the two files are compensated for.
///
/// If `audioOffsetSeconds` is given (see stemaudioalign::measureTrackOffset),
/// every cue and the source's whole beat grid are moved by exactly that much.
///
/// Otherwise, if `target` has a beat grid of its own at a compatible tempo, that grid is
/// kept and the imported cue positions are corrected by the offset between the
/// two grids, which cancels out the stem file's codec delay. The grid's tempo
/// is still set to the source's exact BPM - hand-corrected tempo has to reach
/// the stem track - while its phase stays where the stem file's beats are.
ImportResult importFromOriginal(Track& target,
        const Track& source,
        std::optional<double> audioOffsetSeconds = std::nullopt);

struct GridCopyResult {
    bool beatsCopied = false;
    bool keyCopied = false;
};

/// IDEA-36 (Andy 2026-12-07): stem and original are ONE song, so a beat grid
/// (and key) Andy sets on either half is given to the other half. Unlike
/// importFromOriginal() this works in both directions and touches nothing but
/// the grid, its BPM lock and (optionally) the key - cues, loops and tags stay.
///
/// `offsetSeconds` is how much later the target's audio is than the source's:
/// positive (the codec delay, ~0.1 s) for original -> stem, negative for
/// stem -> original. The source's whole grid is moved by exactly that much.
/// A source without a grid but with a BPM gives the target a constant grid at
/// that tempo. The key is only copied if the source has one.
GridCopyResult copyGridToCounterpart(Track& target,
        const Track& source,
        double offsetSeconds,
        bool copyKey = true);

/// IDEA-36: the source's key onto the target if the source has one and it
/// differs. true = the target's key changed.
bool copyKeyToCounterpart(Track& target, const Track& source);

/// B3 (Andy 2026-12-06): hotcues 1-8 ("bank 1", his tagging cues incl. loops
/// and the marker symbols in their labels) are ONE set per song, shared by the
/// original and its stem file. N2 (Andy, "let's sync all of
/// it"): hotcues 9-16 (bank 2, where Ctrl+B's auto markers go) are shared too.
/// The main cue, intro/outro and the grid stay per file.
constexpr int kSharedHotcueCount = 16;

/// One bank-1 slot, time based so files at different sample rates compare.
struct HotcueSlot {
    bool used = false;
    mixxx::CueType type = mixxx::CueType::Invalid;
    double startSeconds = 0.0;
    double endSeconds = -1.0; // -1 = no end (plain hotcue)
    mixxx::RgbColor color = mixxx::RgbColor(0);
    QString label;
};
using HotcueBank = std::array<HotcueSlot, kSharedHotcueCount>;

/// The track's bank-1 slots (index 0 = hotcue 1).
HotcueBank hotcueBankOf(const Track& track);

/// Same cue once `b` is moved back by `offsetSeconds` (b = a + offset)?
/// Positions within `toleranceSeconds`; colour is ignored between two ONE
/// markers (A3 colours them per file: cyan, red when off the count).
bool sameHotcue(const HotcueSlot& a,
        const HotcueSlot& b,
        double offsetSeconds = 0.0,
        double toleranceSeconds = 0.001);

/// Indices (0-15) of the slots that differ between two looks at one track.
QList<int> changedHotcueSlots(const HotcueBank& before, const HotcueBank& now);

/// Slot `hotcueIndex` (0-15) of `source` onto `target`, moved by
/// `offsetSeconds` (how much later the target's audio is, see
/// copyGridToCounterpart). An empty source slot removes the target's. Type,
/// position(s), label and colour are copied; a ONE marker keeps the target's
/// own colour. true = the target changed.
bool copyHotcueSlotToCounterpart(Track& target,
        const Track& source,
        int hotcueIndex,
        double offsetSeconds);

/// N3 (Andy 2026-12-08): hotcue `from` (0-based) of `track` moves to the free
/// slot `to` - same type, position(s), colour and label. false = `from` is
/// empty or `to` is taken (nothing changed).
bool moveHotcueSlot(Track& track, int from, int to);

/// Outcome of copyCoverFromOriginal().
enum class CoverCopyResult {
    /// The target now shows the source's cover.
    Copied,
    /// The target already pointed at that cover, nothing changed.
    Unchanged,
    /// The source has no cover, the target was left alone.
    NoCoverOnSource,
    /// The source's cover could not be read or stored.
    Failed,
};

/// Andy's B2 (2026-12-06): let a stem track show its original's cover art,
/// in Mixxx only - nothing is ever written into either audio file.
///
/// The target gets a user-selected FILE cover with an absolute path:
/// - source cover is an image file (folder.jpg, ...) -> that same file;
/// - source cover is embedded in the audio file -> the image is extracted once
///   into `coverDirectory` as `<digest>.jpg` (album art is shared, so one file
///   per distinct image) and the target points there.
/// Official Mixxx reads such a cover the same way (same database, only the
/// stem track's existing cover columns change).
CoverCopyResult copyCoverFromOriginal(Track& target,
        const Track& source,
        const QString& coverDirectory);

/// Where copyCoverFromOriginal() keeps extracted covers:
/// `<settingsPath>/andy_stem_covers`.
QString stemCoverDirectory(const QString& settingsPath);

} // namespace stemoriginal
} // namespace mixxx
