#pragma once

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

} // namespace andycuecolor
