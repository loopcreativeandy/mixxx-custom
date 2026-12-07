#include "library/stempairfollower.h"

#include <gtest/gtest.h>

#include "test/librarytest.h"
#include "track/beats.h"
#include "track/keyfactory.h"
#include "track/track.h"

using namespace mixxx::stempair;

namespace {

TrackPointer trackWithBpm(double bpm) {
    TrackPointer pTrack = Track::newTemporary(QStringLiteral("/m/Artist - Title.mp3"));
    pTrack->setAudioProperties(mixxx::audio::ChannelCount(2),
            mixxx::audio::SampleRate(44100),
            mixxx::audio::Bitrate(320),
            mixxx::Duration::fromSeconds(180));
    if (bpm > 0) {
        pTrack->trySetBpm(mixxx::Bpm(bpm));
    }
    return pTrack;
}

PairSide side(int id, double bpm, bool approved = false, const QString& at = QString()) {
    PairSide s;
    s.id = TrackId(QVariant(id));
    s.label = QStringLiteral("Artist - Title");
    s.bpm = bpm;
    s.approved = approved;
    s.approvedAt = QDateTime::fromString(at, Qt::ISODate);
    return s;
}

} // namespace

// IDEA-36: only Andy's own edits travel to the other half.
TEST(StemPairFollowerTest, analysisAndTheFirstGridAreNotHisEdits) {
    TrackPointer pTrack = trackWithBpm(0);
    const Snapshot empty = snapshotOf(*pTrack);
    pTrack->trySetBpm(mixxx::Bpm(120));
    // The very first grid = analysis or a file tag.
    EXPECT_FALSE(isOwnGridEdit(empty, *pTrack, false));

    const Snapshot analysed = snapshotOf(*pTrack);
    pTrack->trySetBpm(mixxx::Bpm(121));
    // Changed by the analyzer thread (re-analysis) -> not his.
    EXPECT_FALSE(isOwnGridEdit(analysed, *pTrack, true));
    // Changed anywhere else -> his.
    EXPECT_TRUE(isOwnGridEdit(analysed, *pTrack, false));
    // Nothing changed -> nothing to do.
    EXPECT_FALSE(isOwnGridEdit(snapshotOf(*pTrack), *pTrack, false));
}

TEST(StemPairFollowerTest, keyEditsFollowTheSameRule) {
    TrackPointer pTrack = trackWithBpm(120);
    const Snapshot noKey = snapshotOf(*pTrack);
    pTrack->setKeys(KeyFactory::makeBasicKeys(
            mixxx::track::io::key::C_MAJOR, mixxx::track::io::key::ANALYZER));
    EXPECT_FALSE(isOwnKeyEdit(noKey, *pTrack, false)); // first key = analysis
    const Snapshot analysed = snapshotOf(*pTrack);
    pTrack->setKeys(KeyFactory::makeBasicKeys(
            mixxx::track::io::key::A_MINOR, mixxx::track::io::key::USER));
    EXPECT_FALSE(isOwnKeyEdit(analysed, *pTrack, true));
    EXPECT_TRUE(isOwnKeyEdit(analysed, *pTrack, false));
}

TEST(StemPairFollowerTest, offsetDirection) {
    // Stem audio 95 ms later: original -> stem moves forward, stem -> original back.
    EXPECT_DOUBLE_EQ(0.095, directedOffset(0.095, false));
    EXPECT_DOUBLE_EQ(-0.095, directedOffset(0.095, true));
}

TEST(StemPairFollowerTest, pairsThatAgreeAreLeftAlone) {
    EXPECT_TRUE(planSync({Pair{side(1, 120.0), side(2, 120.001)}}).isEmpty());
}

TEST(StemPairFollowerTest, theApprovedHalfWins) {
    auto steps = planSync({Pair{side(1, 169.97, true, "2026-12-07T10:00:00"), side(2, 84.98)}});
    ASSERT_EQ(1, steps.size());
    EXPECT_EQ(TrackId(QVariant(1)), steps[0].winner);
    EXPECT_TRUE(steps[0].winnerIsStem);
    EXPECT_TRUE(steps[0].grid);

    steps = planSync({Pair{side(1, 169.97), side(2, 84.98, true, "2026-12-01T10:00:00")}});
    ASSERT_EQ(1, steps.size());
    EXPECT_EQ(TrackId(QVariant(2)), steps[0].winner);
}

TEST(StemPairFollowerTest, bothApprovedTheNewerWinsNeitherTheOriginal) {
    auto steps = planSync({Pair{side(1, 97, true, "2026-12-06T10:00:00"),
            side(2, 96, true, "2026-12-07T09:00:00")}});
    ASSERT_EQ(1, steps.size());
    EXPECT_EQ(TrackId(QVariant(2)), steps[0].winner);

    steps = planSync({Pair{side(1, 97), side(2, 96)}});
    ASSERT_EQ(1, steps.size());
    EXPECT_EQ(TrackId(QVariant(2)), steps[0].winner);
    EXPECT_FALSE(steps[0].winnerIsStem);
}

TEST(StemPairFollowerTest, aHalfWithoutBpmNeverWinsTheGrid) {
    // Original not analysed yet: the stem's BPM goes over (Andy: unanalysed get it too).
    const auto steps = planSync({Pair{side(1, 128), side(2, 0)}});
    ASSERT_EQ(1, steps.size());
    EXPECT_TRUE(steps[0].winnerIsStem);
}

TEST(StemPairFollowerTest, keyOnlyDifference) {
    Pair pair{side(1, 120), side(2, 120)};
    pair.stem.key = mixxx::track::io::key::A_MINOR;
    pair.original.key = mixxx::track::io::key::C_MAJOR;
    const auto steps = planSync({pair});
    ASSERT_EQ(1, steps.size());
    EXPECT_FALSE(steps[0].grid);
    EXPECT_TRUE(steps[0].key);
    EXPECT_FALSE(steps[0].winnerIsStem);
}

class StemPairOffsetTest : public LibraryTest {};

TEST_F(StemPairOffsetTest, offsetCacheRoundTrip) {
    ASSERT_TRUE(ensureOffsetTable(dbConnection()));
    const TrackId stem(QVariant(7));
    const TrackId original(QVariant(3));
    EXPECT_FALSE(cachedOffset(dbConnection(), stem, original).has_value());
    ASSERT_TRUE(storeOffset(dbConnection(), stem, original, 0.097, 0.99));
    ASSERT_TRUE(storeOffset(dbConnection(), stem, original, 0.095, 0.98)); // replaces
    const auto offset = cachedOffset(dbConnection(), stem, original);
    ASSERT_TRUE(offset.has_value());
    EXPECT_DOUBLE_EQ(0.095, *offset);
}
