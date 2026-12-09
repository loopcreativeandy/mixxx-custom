#pragma once

#include <QString>

#include "preferences/usersettings.h"
#include "util/color/rgbcolor.h"

// andy-custom CP147: cue color profiles Tagging / Live.
// A profile = the four [Controls] keys that pick the color of NEW cues
// (auto_hotcue_colors, HotcueDefaultColorIndex, auto_loop_colors,
// LoopDefaultColorIndex). Switching stashes the active keys into the outgoing
// profile and loads the incoming one, so edits in Preferences > Colors belong
// to whichever profile is active.
namespace andycuecolor {

extern const ConfigKey kLiveConfigKey; // [Controls],CueColorProfileLive

bool isLive(const UserSettingsPointer& pConfig);

/// Switch the active profile. No-op if fromLive == toLive.
/// hotcuePaletteSize: size of the active hotcue palette, used for the stock
/// Live colors the first time Live is used (last = orange, second last = white).
void switchProfile(const UserSettingsPointer& pConfig,
        bool fromLive,
        bool toLive,
        int hotcuePaletteSize);

/// The colour a NEW cue gets from the active keys: a loop or a plain hotcue,
/// auto colours by hotcue index, else the configured default index (else the
/// palette default). One place for CueControl, the cue popup and the ❶ marker
/// colouring (andy-custom 2026-12-06). pConfig null → stock default cue colour.
mixxx::RgbColor newCueColor(const UserSettingsPointer& pConfig, bool loop, int hotcueIndex);

/// IDEA-39 (Andy 2026-12-09): everything a NEW hotcue / saved loop set by
/// the user starts with — colour AND label (type symbol / unchecked mark).
struct NewCueStyle {
    mixxx::RgbColor color;
    QString label; ///< empty = no label
};

/// The one rule for a new hotcue (CueControl::hotcueSet):
/// - Live: the Live profile colours (stock orange cue / white loop); a cue is
///   UNCHECKED (◌, faded), a white loop is the not-approved loop.
/// - Tagging, pads 1–8: the cue gets its pad's type (Ⓢ / ❶ / Ⓒ, type colour,
///   checked); a loop is an approved green safe loop.
/// - Tagging, pads 9–16: plain Tagging profile colours (newCueColor).
NewCueStyle newCueStyle(const UserSettingsPointer& pConfig, bool loop, int hotcueIndex);

} // namespace andycuecolor
