#pragma once

#include <QList>
#include <QSet>
#include <QString>
#include <optional>

#include "audio/frame.h"
#include "track/track_decl.h"

/// andy-custom IDEA-43 (Andy 2026-12-16): hotcue 1 always jumps to the start
/// of the song - where Mixxx puts the main cue (first sound).
/// A main cue that is far away from the first sound (moved into the song) is
/// not the start: then the first sound counts (CP222, songStartFrame()).
///
/// The start is placed as an UNCHECKED start marker ("◌ Ⓢ", faded): a marker,
/// but not approved, and an unchecked marker never sets the ONE.
/// - hotcue 1 empty → the start marker goes there;
/// - hotcue 1 already at the start (within half a beat) or already a start
///   marker → nothing changes;
/// - hotcue 1 somewhere else → 1→2, 2→3, ... up to the first free pad of
///   pads 1–8 (nothing after it moves), then the start marker on 1;
/// - pads 1–8 all taken → nothing at all (never into pad 9+).
namespace mixxx::startcue {

/// Only bank 1 (pads 1–8) is ever shifted.
constexpr int kBankSlots = 8;

/// A main cue further away from the first sound than this is not the start.
constexpr double kMaxCueToFirstSoundSeconds = 2.0;

enum class Action {
    NoStart,      ///< no main cue yet (not analysed) - nothing to do
    AlreadyThere, ///< hotcue 1 is at the start / is a start marker already
    Add,          ///< hotcue 1 is empty: the start marker goes there
    Shift,        ///< hotcue 1..freeSlot move up one pad, start marker on 1
    Full,         ///< pads 1–8 all taken: nothing changes
};

struct Plan {
    Action action = Action::NoStart;
    int freeSlot = -1; ///< Shift: 0-based slot that gets the last moved cue
};

/// Pure planner. `taken` = 0-based hotcue slots in use; `hotcue1Frame` = where
/// hotcue 1 starts (nullopt = slot 0 empty); `hotcue1IsStart` = hotcue 1
/// already carries the start type (checked or not).
Plan plan(const QSet<int>& taken,
        std::optional<double> hotcue1Frame,
        bool hotcue1IsStart,
        std::optional<double> startFrame,
        double toleranceFrames);

/// Where the song starts, in frames: the main cue, or the first sound when the
/// two are more than kMaxCueToFirstSoundSeconds apart. nullopt = no main cue.
std::optional<double> songStartFrame(std::optional<double> mainCueFrame,
        std::optional<double> firstSoundFrame,
        double sampleRate);

/// Half a beat at `bpm` (0.25 s without a BPM), in frames.
double toleranceFrames(double bpm, double sampleRate);

/// The label of the auto start marker: "◌ Ⓢ".
QString startMarkerLabel();

struct Result {
    Plan plan;
    /// Shift only: where hotcue 1 was when it was the song's default ONE (a
    /// plain cue) - the caller keeps the ONE there (soft ONE), so moving the
    /// cue to pad 2 does not move the ONE.
    std::optional<audio::FramePos> keepOneAt;
};

/// What applyToTrack() would do, without changing anything.
Plan planForTrack(const Track& track);
/// Places the start marker on `track` (shifting pads 1..k when needed).
/// Through the Track object: a deck with the song loaded sees it at once and
/// Mixxx saves the cues the normal way. Safe from the analyzer thread.
Result applyToTrack(Track& track);
/// applyToTrack() + the soft ONE (queued to the bar-grid store's thread).
Result applyAndKeepOne(const TrackPointer& pTrack);

} // namespace mixxx::startcue
