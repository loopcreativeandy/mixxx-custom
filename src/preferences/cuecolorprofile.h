#pragma once

#include "preferences/usersettings.h"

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

} // namespace andycuecolor
