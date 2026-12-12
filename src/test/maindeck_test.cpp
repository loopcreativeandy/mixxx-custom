#include "recording/maindeck.h"

#include <gtest/gtest.h>

using namespace maindeck;

namespace {
// One tick per second, like the recording manager's timer.
void run(Tracker* pTracker, const QList<Level>& levels, qint64 fromSec, qint64 toSec) {
    for (qint64 s = fromSec; s < toSec; ++s) {
        pTracker->tick(levels, s * 1000, (s + 1) * 1000);
    }
}
} // namespace

TEST(MainDeckTest, BandWeightIsBassHeavyAndIgnoresBoosts) {
    EXPECT_DOUBLE_EQ(1.0, bandWeightedGain(1.0, 1.0, 1.0));
    EXPECT_DOUBLE_EQ(1.0, bandWeightedGain(4.0, 2.0, 1.5));
    EXPECT_DOUBLE_EQ(0.0, bandWeightedGain(0.0, 0.0, 0.0));
    // Bass killed = only half the song.
    EXPECT_DOUBLE_EQ(0.5, bandWeightedGain(0.0, 1.0, 1.0));
    EXPECT_LT(bandWeightedGain(0.0, 1.0, 1.0), bandWeightedGain(1.0, 1.0, 0.0));
}

TEST(MainDeckTest, FirstSongIsMainAfterTheHold) {
    Tracker tracker;
    run(&tracker, {{0, 0.3}}, 10, 13);
    EXPECT_EQ(-1, tracker.mainSince(0));
    run(&tracker, {{0, 0.3}}, 13, 14);
    // Counted from the start of the hold, not its end.
    EXPECT_EQ(10 * 1000, tracker.mainSince(0));
}

TEST(MainDeckTest, QuietIntroDoesNotCountUntilItIsAsLoud) {
    Tracker tracker;
    run(&tracker, {{0, 1.0}}, 0, 60);
    // Song 1 comes in quietly for two minutes ...
    run(&tracker, {{0, 1.0}, {1, 0.4}}, 60, 180);
    EXPECT_EQ(-1, tracker.mainSince(1));
    // ... then its fader goes up to the same level.
    run(&tracker, {{0, 1.0}, {1, 1.0}}, 180, 200);
    EXPECT_EQ(180 * 1000, tracker.mainSince(1));
    EXPECT_EQ(0, tracker.mainSince(0));
}

TEST(MainDeckTest, AQuickFaderFlickDoesNotCount) {
    Tracker tracker;
    run(&tracker, {{0, 1.0}}, 0, 30);
    run(&tracker, {{0, 1.0}, {1, 0.2}}, 30, 60);
    run(&tracker, {{0, 1.0}, {1, 1.0}}, 60, 62);
    run(&tracker, {{0, 1.0}, {1, 0.2}}, 62, 90);
    EXPECT_EQ(-1, tracker.mainSince(1));
    run(&tracker, {{0, 0.5}, {1, 1.0}}, 90, 100);
    EXPECT_EQ(90 * 1000, tracker.mainSince(1));
}

TEST(MainDeckTest, KeepsTheFirstMainMoment) {
    Tracker tracker;
    run(&tracker, {{0, 1.0}}, 0, 10);
    run(&tracker, {{0, 0.1}, {1, 1.0}}, 10, 20);
    run(&tracker, {{0, 1.0}, {1, 0.1}}, 20, 30);
    EXPECT_EQ(0, tracker.mainSince(0));
    EXPECT_EQ(10 * 1000, tracker.mainSince(1));
}

TEST(MainDeckTest, SilenceResetsTheHold) {
    Tracker tracker;
    run(&tracker, {{0, 1.0}}, 0, 2);
    run(&tracker, {}, 2, 5);
    run(&tracker, {{0, 1.0}}, 5, 9);
    EXPECT_EQ(5 * 1000, tracker.mainSince(0));
}

TEST(MainDeckTest, SameSongOnTwoDecksCountsOnce) {
    Tracker tracker;
    run(&tracker, {{0, 1.0}, {1, 0.2}, {1, 1.0}}, 0, 5);
    EXPECT_EQ(0, tracker.mainSince(1));
}

TEST(MainDeckTest, LongTickCountsAtOnce) {
    // The timer may fire late under load.
    Tracker tracker;
    tracker.tick({{3, 0.8}}, 1000, 6000);
    EXPECT_EQ(1000, tracker.mainSince(3));
}
