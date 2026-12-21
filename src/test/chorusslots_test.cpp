#include "library/chorusslots.h"

#include <gtest/gtest.h>

#include "track/bargrid.h"
#include "track/track.h"
#include "util/defs.h"

// ANDY'S WISH (2026-12-21, Hey Clawy voice): chorus markers should go to the
// markers nine and upwards, "the two to eight hot cues I want to save for
// loops". Existing songs: "yes, it should move them up automatically". Plain
// hotcues "stay where they are unless they're hot cues for chorus ... the one
// should stay put, so for now let's just do chorus markers". Pads 9-16 full:
// "it should push past sixteen".

using namespace mixxx;
namespace cs = mixxx::chorusslots;
namespace bg = mixxx::bargrid;

namespace {

constexpr double kBeatFrames = 24000.0; // 120 BPM at 48 kHz

TrackPointer newTrack() {
    TrackPointer pTrack(Track::newTemporary());
    pTrack->setAudioProperties(audio::ChannelCount(2),
            audio::SampleRate(48000),
            audio::Bitrate(),
            mixxx::Duration::fromSeconds(180));
    pTrack->trySetBpm(120.0);
    return pTrack;
}

CuePointer hotcue(const TrackPointer& pTrack,
        int slot,
        double frame,
        const QString& label = QString(),
        CueType type = CueType::HotCue,
        RgbColor color = RgbColor(0x123456)) {
    const CuePointer pCue = pTrack->createAndAddCue(type,
            slot,
            audio::FramePos(frame),
            type == CueType::Loop ? audio::FramePos(frame + 4 * kBeatFrames)
                                  : audio::kInvalidFramePos,
            color);
    pCue->setLabel(label);
    return pCue;
}

QString chorus(const QString& name = QString()) {
    return bg::markedLabel(bg::MarkerKind::Chorus, name);
}

QString kindLabel(bg::MarkerKind kind) {
    return bg::markedLabel(kind, QString());
}

} // namespace

TEST(ChorusSlotsTest, ChorusMarkerOnPadsTwoToEightMovesToPadNine) {
    const TrackPointer pTrack = newTrack();
    hotcue(pTrack, 3, 64 * kBeatFrames, chorus(QStringLiteral("big")), CueType::HotCue,
            bg::kStartChorusColor);
    const cs::Plan plan = cs::applyToTrack(*pTrack);
    ASSERT_EQ(1, plan.moves.size());
    EXPECT_EQ((cs::Move{3, 8}), plan.moves.first());
    EXPECT_FALSE(pTrack->findHotcueByIndex(3)); // pad 4 free for a loop
    const CuePointer pMoved = pTrack->findHotcueByIndex(8);
    ASSERT_TRUE(pMoved);
    // Same position, name and colour: the ONE / bar grid stays where it was.
    EXPECT_DOUBLE_EQ(64 * kBeatFrames, pMoved->getPosition().value());
    EXPECT_EQ(chorus(QStringLiteral("big")), pMoved->getLabel());
    EXPECT_EQ(bg::kStartChorusColor, pMoved->getColor());
}

TEST(ChorusSlotsTest, PadOnePlainHotcuesLoopsAndOtherMarkersStayPut) {
    const TrackPointer pTrack = newTrack();
    hotcue(pTrack, 0, 0, kindLabel(bg::MarkerKind::Phrase));    // ❶ on pad 1
    hotcue(pTrack, 1, 8 * kBeatFrames);                          // plain hotcue
    hotcue(pTrack, 2, 16 * kBeatFrames, kindLabel(bg::MarkerKind::Phrase)); // ❶ on pad 3
    hotcue(pTrack, 4, 32 * kBeatFrames, kindLabel(bg::MarkerKind::Drop));
    hotcue(pTrack, 5, 40 * kBeatFrames, chorus(), CueType::Loop); // a loop named Ⓒ
    hotcue(pTrack, 6, 48 * kBeatFrames, kindLabel(bg::MarkerKind::Start));
    const cs::Plan plan = cs::applyToTrack(*pTrack);
    EXPECT_TRUE(plan.moves.isEmpty());
    for (int slot : {0, 1, 2, 4, 5, 6}) {
        EXPECT_TRUE(pTrack->findHotcueByIndex(slot)) << "pad " << slot + 1;
    }
    EXPECT_FALSE(pTrack->findHotcueByIndex(8));
}

TEST(ChorusSlotsTest, ChorusOnPadOneStays) {
    const TrackPointer pTrack = newTrack();
    hotcue(pTrack, 0, 0, chorus());
    EXPECT_TRUE(cs::planForTrack(*pTrack).moves.isEmpty());
}

TEST(ChorusSlotsTest, UncheckedAndMultiTypeChorusMarkersMoveToo) {
    const TrackPointer pTrack = newTrack();
    hotcue(pTrack, 1, 16 * kBeatFrames, bg::uncheckedLabel(chorus()));
    hotcue(pTrack,
            5,
            64 * kBeatFrames,
            bg::markedLabel(QList<bg::MarkerKind>{bg::MarkerKind::Chorus, bg::MarkerKind::Phrase},
                    QString()));
    const cs::Plan plan = cs::applyToTrack(*pTrack);
    EXPECT_EQ((QList<cs::Move>{{1, 8}, {5, 9}}), plan.moves);
    EXPECT_FALSE(pTrack->findHotcueByIndex(1));
    EXPECT_FALSE(pTrack->findHotcueByIndex(5));
}

TEST(ChorusSlotsTest, TakenUpperPadsAreSkippedAutoMarkersStay) {
    const TrackPointer pTrack = newTrack();
    hotcue(pTrack, 8, 10 * kBeatFrames, bg::autoMarkerLabel(bg::MarkerKind::TempoChange,
                                                QStringLiteral("123>102")));
    hotcue(pTrack, 9, 12 * kBeatFrames, bg::autoMarkerLabel(bg::MarkerKind::KeyChange,
                                                QStringLiteral("+2")));
    hotcue(pTrack, 3, 64 * kBeatFrames, chorus());
    hotcue(pTrack, 4, 96 * kBeatFrames, chorus());
    const cs::Plan plan = cs::applyToTrack(*pTrack);
    EXPECT_EQ((QList<cs::Move>{{3, 10}, {4, 11}}), plan.moves);
    EXPECT_TRUE(pTrack->findHotcueByIndex(8));
    EXPECT_TRUE(pTrack->findHotcueByIndex(9));
}

TEST(ChorusSlotsTest, PadsNineToSixteenFullPushesPastSixteen) {
    const TrackPointer pTrack = newTrack();
    for (int slot = 8; slot < 16; ++slot) {
        hotcue(pTrack, slot, slot * kBeatFrames);
    }
    hotcue(pTrack, 6, 128 * kBeatFrames, chorus());
    const cs::Plan plan = cs::applyToTrack(*pTrack);
    EXPECT_EQ((QList<cs::Move>{{6, 16}}), plan.moves); // pad 17
    EXPECT_EQ(0, plan.stuck);
}

TEST(ChorusSlotsTest, AllPadsFullLeavesTheChorusWhereItIs) {
    QList<QPair<int, QString>> hotcues{{2, chorus()}};
    QSet<int> taken;
    for (int slot = 0; slot < kMaxNumberOfHotcues; ++slot) {
        taken.insert(slot);
    }
    const cs::Plan plan = cs::plan(hotcues, taken);
    EXPECT_TRUE(plan.moves.isEmpty());
    EXPECT_EQ(1, plan.stuck);
}

TEST(ChorusSlotsTest, StemPairGetsTheSamePadOnBothFiles) {
    // The original already uses pad 9: the stem's chorus skips it too.
    const cs::Plan plan = cs::plan({{3, chorus()}}, {3}, {3, 8});
    EXPECT_EQ((QList<cs::Move>{{3, 9}}), plan.moves);
}

TEST(ChorusSlotsTest, MovingTwiceChangesNothing) {
    const TrackPointer pTrack = newTrack();
    hotcue(pTrack, 3, 64 * kBeatFrames, chorus());
    EXPECT_EQ(1, cs::applyToTrack(*pTrack).moves.size());
    EXPECT_TRUE(cs::applyToTrack(*pTrack).moves.isEmpty());
}
