#include <gtest/gtest.h>

#include "preferences/cuecolorprofile.h"
#include "test/mixxxtest.h"
#include "track/bargrid.h"

// ANDY'S WISH (voice note, 2026-11-24): two cue color modes,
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
    // Andy, same day: "what happens if I change the default colors manually?"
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

// IDEA-39 (Andy 2026-12-09): Tagging types new cues by pad, Live
// sets plain unchecked cues.
TEST_F(CueColorProfileTest, Idea39TaggingTypesByPad) {
    namespace bg = mixxx::bargrid;
    setTaggingColors();
    // pad 1 = Start (blue), pads 2-3 = ONE, 4-6 = Chorus, 7-8 = ONE
    auto style = andycuecolor::newCueStyle(config(), false, 0);
    EXPECT_EQ(bg::MarkerKind::Start, bg::markerKindOf(style.label));
    EXPECT_EQ(bg::kPhraseColor, style.color);
    style = andycuecolor::newCueStyle(config(), false, 4);
    EXPECT_EQ(bg::MarkerKind::Chorus, bg::markerKindOf(style.label));
    EXPECT_EQ(bg::kStartChorusColor, style.color);
    style = andycuecolor::newCueStyle(config(), false, 7);
    EXPECT_EQ(bg::MarkerKind::Phrase, bg::markerKindOf(style.label));
    EXPECT_FALSE(style.label.startsWith(bg::kUncheckedMark)); // typed = checked
    // loops on 1-8 = approved green, whatever the loop colour setting
    config()->setValue(kLoop, kWhite);
    EXPECT_EQ(bg::kSafeLoopColor, andycuecolor::newCueStyle(config(), true, 5).color);
    EXPECT_TRUE(andycuecolor::newCueStyle(config(), true, 5).label.isEmpty());
    // pads 9-16: plain Tagging colours, no type
    setTaggingColors();
    style = andycuecolor::newCueStyle(config(), false, 8);
    EXPECT_TRUE(style.label.isEmpty());
    EXPECT_EQ(andycuecolor::newCueColor(config(), false, 8), style.color);
    EXPECT_EQ(andycuecolor::newCueColor(config(), true, 12),
            andycuecolor::newCueStyle(config(), true, 12).color);
}

TEST_F(CueColorProfileTest, Idea39LiveIsPlainAndUnchecked) {
    namespace bg = mixxx::bargrid;
    setTaggingColors();
    andycuecolor::switchProfile(config(), false, true, kPaletteSize);
    for (int pad : {0, 4, 7, 9}) {
        const auto cue = andycuecolor::newCueStyle(config(), false, pad);
        EXPECT_EQ(bg::MarkerKind::None, bg::markerKindOf(cue.label)) << pad;
        EXPECT_TRUE(cue.label.startsWith(bg::kUncheckedMark)) << pad;
        EXPECT_EQ(andycuecolor::newCueColor(config(), false, pad), cue.color) << pad;
        const auto loop = andycuecolor::newCueStyle(config(), true, pad);
        EXPECT_TRUE(loop.label.isEmpty()) << pad;
        EXPECT_NE(bg::kSafeLoopColor, loop.color) << pad; // stock white
    }
}
