#include <gtest/gtest.h>

#include "preferences/cuecolorprofile.h"
#include "test/mixxxtest.h"

// ANDY'S WISH (Hey Clawy voice 2026-11-24 21:32-21:40): two cue color modes,
// switched like Zouk/Fusion. Tagging = his colors now (hotcue yellow, loop
// green). Live = Mixxx stock (hotcue orange, loop white), so a quick hotcue
// set mid-set is recognisable as temporary. Mixxx remembers the last mode.

namespace {

// Mixxx Hotcue Colors palette: red, green, celeste, yellow, blue, purple,
// pink, white, orange
constexpr int kPaletteSize = 9;
constexpr int kGreen = 1;
constexpr int kYellow = 3;
constexpr int kWhite = 7;
constexpr int kOrange = 8;

const ConfigKey kHotcue("[Controls]", "HotcueDefaultColorIndex");
const ConfigKey kLoop("[Controls]", "LoopDefaultColorIndex");
const ConfigKey kAutoHotcue("[Controls]", "auto_hotcue_colors");
const ConfigKey kAutoLoop("[Controls]", "auto_loop_colors");

class CueColorProfileTest : public MixxxTest {
  protected:
    void setTaggingColors() {
        config()->setValue(kAutoHotcue, false);
        config()->setValue(kHotcue, kYellow);
        config()->setValue(kAutoLoop, false);
        config()->setValue(kLoop, kGreen);
    }
};

TEST_F(CueColorProfileTest, FirstLiveIsMixxxStockOrangeAndWhite) {
    setTaggingColors();
    andycuecolor::switchProfile(config(), false, true, kPaletteSize);
    EXPECT_EQ(kOrange, config()->getValue(kHotcue, -1));
    EXPECT_EQ(kWhite, config()->getValue(kLoop, -1));
    EXPECT_FALSE(config()->getValue(kAutoHotcue, true));
    EXPECT_FALSE(config()->getValue(kAutoLoop, true));
    EXPECT_TRUE(andycuecolor::isLive(config()));
}

TEST_F(CueColorProfileTest, BackToTaggingRestoresYellowAndGreen) {
    setTaggingColors();
    andycuecolor::switchProfile(config(), false, true, kPaletteSize);
    andycuecolor::switchProfile(config(), true, false, kPaletteSize);
    EXPECT_EQ(kYellow, config()->getValue(kHotcue, -1));
    EXPECT_EQ(kGreen, config()->getValue(kLoop, -1));
    EXPECT_FALSE(andycuecolor::isLive(config()));
}

TEST_F(CueColorProfileTest, PreferencesEditBelongsToActiveProfile) {
    // Andy 21:47: "what happens if I change the default colors manually?"
    // -> the change is kept in the mode that was active, the other mode
    // keeps its own colors.
    setTaggingColors();
    andycuecolor::switchProfile(config(), false, true, kPaletteSize);
    config()->setValue(kHotcue, 0); // red while Live
    andycuecolor::switchProfile(config(), true, false, kPaletteSize);
    EXPECT_EQ(kYellow, config()->getValue(kHotcue, -1));
    andycuecolor::switchProfile(config(), false, true, kPaletteSize);
    EXPECT_EQ(0, config()->getValue(kHotcue, -1));
    EXPECT_EQ(kWhite, config()->getValue(kLoop, -1));
}

TEST_F(CueColorProfileTest, SameModeIsNoOp) {
    setTaggingColors();
    andycuecolor::switchProfile(config(), false, false, kPaletteSize);
    EXPECT_EQ(kYellow, config()->getValue(kHotcue, -1));
    EXPECT_FALSE(config()->exists(ConfigKey("[CueColorProfile_Tagging]", "HotcueDefaultColorIndex")));
}

TEST_F(CueColorProfileTest, ModeIsRemembered) {
    setTaggingColors();
    andycuecolor::switchProfile(config(), false, true, kPaletteSize);
    EXPECT_TRUE(config()->getValue(andycuecolor::kLiveConfigKey, false));
}

} // namespace
