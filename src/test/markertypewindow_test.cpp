#include "mixer/markertypewindow.h"

#include <gtest/gtest.h>

#include "test/mixxxtest.h"
#include "track/bargrid.h"
#include "track/track.h"

namespace bg = mixxx::bargrid;

// andy-custom A4: hotcue + letter type window (Andy 2026-12-07).
class MarkerTypeWindowTest : public MixxxTest {
  protected:
    TrackPointer trackWithCue(mixxx::CueType type) {
        TrackPointer pTrack = Track::newTemporary(QStringLiteral("/m/Artist - Title.mp3"));
        pTrack->createAndAddCue(type,
                2,
                mixxx::audio::FramePos(44100),
                type == mixxx::CueType::Loop ? mixxx::audio::FramePos(88200)
                                             : mixxx::audio::kInvalidFramePos,
                bg::kNoTypeColor);
        return pTrack;
    }
};

TEST_F(MarkerTypeWindowTest, LetterTypesTheNewCueAndIsSwallowedOnce) {
    MarkerTypeWindow window(config(), nullptr);
    const TrackPointer pTrack = trackWithCue(mixxx::CueType::HotCue);
    EXPECT_FALSE(window.handleKey(Qt::Key_C, Qt::NoModifier)); // closed: nothing
    window.open(pTrack, 2, QStringLiteral("[Channel1]"));
    ASSERT_TRUE(window.isOpen());
    EXPECT_TRUE(window.handleKey(Qt::Key_C, Qt::NoModifier));
    EXPECT_EQ(bg::MarkerKind::Chorus, bg::markerKindOf(pTrack->findHotcueByIndex(2)->getLabel()));
    EXPECT_EQ(bg::kStartChorusColor, pTrack->findHotcueByIndex(2)->getColor());
    // one key per window: the next C is a normal key again
    EXPECT_FALSE(window.isOpen());
    EXPECT_FALSE(window.handleKey(Qt::Key_D, Qt::NoModifier));
    EXPECT_EQ(bg::MarkerKind::Chorus, bg::markerKindOf(pTrack->findHotcueByIndex(2)->getLabel()));
}

TEST_F(MarkerTypeWindowTest, OtherKeysAndModifiersCloseSilently) {
    MarkerTypeWindow window(config(), nullptr);
    const TrackPointer pTrack = trackWithCue(mixxx::CueType::HotCue);
    window.open(pTrack, 2, QStringLiteral("[Channel1]"));
    EXPECT_FALSE(window.handleKey(Qt::Key_X, Qt::NoModifier));
    EXPECT_FALSE(window.isOpen());
    window.open(pTrack, 2, QStringLiteral("[Channel1]"));
    EXPECT_FALSE(window.handleKey(Qt::Key_C, Qt::ShiftModifier)); // deck shortcut
    EXPECT_FALSE(window.isOpen());
    EXPECT_EQ(bg::MarkerKind::None, bg::markerKindOf(pTrack->findHotcueByIndex(2)->getLabel()));
    // keypad Enter counts: checked
    bg::setUnchecked(pTrack->findHotcueByIndex(2).get(), true);
    window.open(pTrack, 2, QStringLiteral("[Channel1]"));
    EXPECT_TRUE(window.handleKey(Qt::Key_Enter, Qt::KeypadModifier));
    EXPECT_FALSE(bg::isUnchecked(*pTrack->findHotcueByIndex(2)));
    // no such hotcue → the window doesn't open
    window.open(pTrack, 5, QStringLiteral("[Channel1]"));
    EXPECT_FALSE(window.isOpen());
}

TEST_F(MarkerTypeWindowTest, EnterMakesALoopSafe) {
    MarkerTypeWindow window(config(), nullptr);
    const TrackPointer pTrack = trackWithCue(mixxx::CueType::Loop);
    window.open(pTrack, 2, QStringLiteral("[Channel2]"));
    EXPECT_FALSE(window.handleKey(Qt::Key_C, Qt::NoModifier)); // letters: not for loops
    EXPECT_EQ(bg::kNoTypeColor, pTrack->findHotcueByIndex(2)->getColor());
    window.open(pTrack, 2, QStringLiteral("[Channel2]"));
    EXPECT_TRUE(window.handleKey(Qt::Key_Return, Qt::NoModifier));
    EXPECT_EQ(bg::kSafeLoopColor, pTrack->findHotcueByIndex(2)->getColor());
}

TEST_F(MarkerTypeWindowTest, TimesOut) {
    MarkerTypeWindow window(config(), nullptr);
    const TrackPointer pTrack = trackWithCue(mixxx::CueType::HotCue);
    window.open(pTrack, 2, QStringLiteral("[Channel1]"));
    window.close(); // what the 3-s timer calls
    EXPECT_FALSE(window.handleKey(Qt::Key_C, Qt::NoModifier));
}
