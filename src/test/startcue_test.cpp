#include "library/startcue.h"

#include <gtest/gtest.h>

#include "library/searchquery.h"
#include "track/bargrid.h"
#include "track/track.h"

// ANDY'S WISH (2026-12-16, Hey Clawy voice): "hot cue one should just always be
// the very start of the song ... where it would usually set the zero cue point
// ... as an unapproved marker, but a marker nonetheless." "An unapproved marker
// should not set a one ... my first marker should set the one." "If my one
// matches your one then don't do anything with it. If your one doesn't match
// my one, move one to two, two to three until there is a free one." "It should
// definitely not push onto the nine. If all the hot cues are taken, then it
// should not add a one at all."

using namespace mixxx;
namespace sc = mixxx::startcue;
namespace bg = mixxx::bargrid;

namespace {

constexpr auto kSampleRate = audio::SampleRate(48000);
constexpr double kBeatFrames = 24000.0; // 120 BPM
constexpr double kStart = 4800.0;       // first sound at 0.1 s

TrackPointer analysedTrack(double mainCue = kStart) {
    TrackPointer pTrack(Track::newTemporary());
    pTrack->setAudioProperties(audio::ChannelCount(2),
            kSampleRate,
            audio::Bitrate(),
            mixxx::Duration::fromSeconds(180));
    pTrack->trySetBpm(120.0);
    pTrack->setMainCuePosition(audio::FramePos(mainCue));
    // The silence analyzer ran: intro cue at the first sound.
    pTrack->createAndAddCue(CueType::Intro,
            Cue::kNoHotCue,
            audio::FramePos(mainCue),
            audio::kInvalidFramePos);
    return pTrack;
}

CuePointer hotcue(const TrackPointer& pTrack,
        int slot,
        double frame,
        const QString& label = QString(),
        CueType type = CueType::HotCue) {
    const CuePointer pCue = pTrack->createAndAddCue(type,
            slot,
            audio::FramePos(frame),
            type == CueType::Loop ? audio::FramePos(frame + 4 * kBeatFrames)
                                  : audio::kInvalidFramePos,
            RgbColor(0x123456));
    pCue->setLabel(label);
    return pCue;
}

double frameOf(const TrackPointer& pTrack, int slot) {
    const CuePointer pCue = pTrack->findHotcueByIndex(slot);
    return pCue ? pCue->getPosition().value() : -1.0;
}

bool isUncheckedStart(const CuePointer& pCue) {
    return pCue && pCue->getType() == CueType::HotCue &&
            pCue->getLabel() == sc::startMarkerLabel() &&
            pCue->getColor() == bg::kStartColor;
}

} // namespace

TEST(StartCueTest, EmptyHotcueOneGetsAnUncheckedStartMarkerAtTheCuePoint) {
    const TrackPointer pTrack = analysedTrack();
    hotcue(pTrack, 2, 10 * kBeatFrames);
    EXPECT_EQ(sc::Action::Add, sc::applyToTrack(*pTrack).plan.action);
    const CuePointer pStart = pTrack->findHotcueByIndex(0);
    ASSERT_TRUE(isUncheckedStart(pStart));
    EXPECT_DOUBLE_EQ(kStart, pStart->getPosition().value());
    EXPECT_TRUE(pStart->getLabel().startsWith(bg::kUncheckedMark)); // "◌ Ⓢ"
    EXPECT_TRUE(bg::hasMarkerKind(pStart->getLabel(), bg::MarkerKind::Start));
    EXPECT_DOUBLE_EQ(10 * kBeatFrames, frameOf(pTrack, 2)); // his cue untouched
}

TEST(StartCueTest, HisHotcueOneAtTheStartIsLeftAlone) {
    const TrackPointer pTrack = analysedTrack();
    // a third of a beat off the cue point = "matches"
    hotcue(pTrack, 0, kStart + kBeatFrames / 3, QStringLiteral("mine"));
    EXPECT_EQ(sc::Action::AlreadyThere, sc::applyToTrack(*pTrack).plan.action);
    EXPECT_EQ(QStringLiteral("mine"), pTrack->findHotcueByIndex(0)->getLabel());
    EXPECT_FALSE(pTrack->findHotcueByIndex(1));
    // running twice changes nothing either
    EXPECT_EQ(sc::Action::AlreadyThere, sc::applyToTrack(*pTrack).plan.action);
}

TEST(StartCueTest, HotcuesMoveUpUntilTheFirstFreePadThenStartOnOne) {
    const TrackPointer pTrack = analysedTrack();
    hotcue(pTrack, 0, 16 * kBeatFrames, QStringLiteral("one"));
    hotcue(pTrack, 1, 32 * kBeatFrames, QString(), CueType::Loop);
    hotcue(pTrack, 2, 48 * kBeatFrames, bg::kChorusMarker);
    // pad 4 free → stops there; pad 5 does not move
    hotcue(pTrack, 4, 80 * kBeatFrames, QStringLiteral("five"));
    const sc::Result result = sc::applyToTrack(*pTrack);
    EXPECT_EQ(sc::Action::Shift, result.plan.action);
    EXPECT_EQ(3, result.plan.freeSlot);
    ASSERT_TRUE(isUncheckedStart(pTrack->findHotcueByIndex(0)));
    EXPECT_DOUBLE_EQ(16 * kBeatFrames, frameOf(pTrack, 1));
    EXPECT_EQ(QStringLiteral("one"), pTrack->findHotcueByIndex(1)->getLabel());
    EXPECT_EQ(CueType::Loop, pTrack->findHotcueByIndex(2)->getType());
    EXPECT_DOUBLE_EQ(32 * kBeatFrames, frameOf(pTrack, 2));
    EXPECT_EQ(bg::kChorusMarker, pTrack->findHotcueByIndex(3)->getLabel());
    EXPECT_DOUBLE_EQ(80 * kBeatFrames, frameOf(pTrack, 4));
    EXPECT_FALSE(pTrack->findHotcueByIndex(5));
    // his plain hotcue 1 was the default ONE: the caller keeps it there
    ASSERT_TRUE(result.keepOneAt);
    EXPECT_DOUBLE_EQ(16 * kBeatFrames, result.keepOneAt->value());
}

// CP222: "the very start of the song" is the first sound, also when the cue
// point was moved into the middle of the song.
TEST(StartCueTest, CuePointInTheMiddleOfTheSongIsNotTheStart) {
    const auto withFirstSound = [](double mainCue) {
        const TrackPointer pTrack = analysedTrack(mainCue);
        pTrack->createAndAddCue(CueType::N60dBSound,
                Cue::kNoHotCue,
                audio::FramePos(kStart),
                audio::FramePos(170.0 * kSampleRate.value()));
        return pTrack;
    };
    const double farCue = 100 * kBeatFrames; // 50 s
    TrackPointer pTrack = withFirstSound(farCue);
    EXPECT_EQ(sc::Action::Add, sc::applyToTrack(*pTrack).plan.action);
    ASSERT_TRUE(isUncheckedStart(pTrack->findHotcueByIndex(0)));
    EXPECT_DOUBLE_EQ(kStart, frameOf(pTrack, 0));
    EXPECT_DOUBLE_EQ(farCue, pTrack->getMainCuePosition().value()); // cue point stays

    // his hotcue 1 already at the first sound: nothing moves
    pTrack = withFirstSound(farCue);
    hotcue(pTrack, 0, kStart, QStringLiteral("mine"));
    EXPECT_EQ(sc::Action::AlreadyThere, sc::applyToTrack(*pTrack).plan.action);
    EXPECT_FALSE(pTrack->findHotcueByIndex(1));

    // his hotcue 1 at the moved cue point is not the start: it goes to pad 2
    pTrack = withFirstSound(farCue);
    hotcue(pTrack, 0, farCue, QStringLiteral("mine"));
    EXPECT_EQ(sc::Action::Shift, sc::applyToTrack(*pTrack).plan.action);
    EXPECT_DOUBLE_EQ(kStart, frameOf(pTrack, 0));
    EXPECT_DOUBLE_EQ(farCue, frameOf(pTrack, 1));

    // a cue point close to the first sound still wins (his fine adjustment)
    const double nearCue = kStart + 1.5 * kSampleRate.value();
    pTrack = withFirstSound(nearCue);
    EXPECT_EQ(sc::Action::Add, sc::applyToTrack(*pTrack).plan.action);
    EXPECT_DOUBLE_EQ(nearCue, frameOf(pTrack, 0));
}

TEST(StartCueTest, FullPadsOneToEightGetNothingAndNeverPadNine) {
    const TrackPointer pTrack = analysedTrack();
    for (int slot = 0; slot < 8; ++slot) {
        hotcue(pTrack, slot, (slot + 1) * 16 * kBeatFrames);
    }
    EXPECT_EQ(sc::Action::Full, sc::applyToTrack(*pTrack).plan.action);
    EXPECT_FALSE(pTrack->findHotcueByIndex(8));
    EXPECT_DOUBLE_EQ(16 * kBeatFrames, frameOf(pTrack, 0));
    EXPECT_FALSE(isUncheckedStart(pTrack->findHotcueByIndex(0)));
}

TEST(StartCueTest, NotAnalysedYetGetsNothing) {
    TrackPointer pTrack(Track::newTemporary());
    pTrack->setAudioProperties(audio::ChannelCount(2),
            kSampleRate,
            audio::Bitrate(),
            mixxx::Duration::fromSeconds(180));
    pTrack->setMainCuePosition(audio::kStartFramePos); // default, no intro cue
    EXPECT_EQ(sc::Action::NoStart, sc::applyToTrack(*pTrack).plan.action);
    EXPECT_FALSE(pTrack->findHotcueByIndex(0));
}

TEST(StartCueTest, ToleranceIsHalfABeat) {
    EXPECT_DOUBLE_EQ(12000.0, sc::toleranceFrames(120.0, 48000.0));
    EXPECT_DOUBLE_EQ(12000.0, sc::toleranceFrames(0.0, 48000.0)); // 0.25 s
    const QSet<int> taken{0};
    EXPECT_EQ(sc::Action::AlreadyThere, sc::plan(taken, 1000.0 + 12000.0, false, 1000.0, 12000.0).action);
    EXPECT_EQ(sc::Action::Shift, sc::plan(taken, 1000.0 + 12001.0, false, 1000.0, 12000.0).action);
    // a start marker he moved stays where he put it
    EXPECT_EQ(sc::Action::AlreadyThere, sc::plan(taken, 90000.0, true, 1000.0, 12000.0).action);
}

TEST(StartCueTest, UncheckedStartMarkerNeverSetsTheOne) {
    const BeatsPointer pBeats =
            Beats::fromConstTempo(kSampleRate, audio::FramePos(kStart), Bpm(120.0));
    const auto cue = [](int slot, double frame, const QString& label) {
        return CuePointer(new Cue(DbId(QVariant(1)),
                CueType::HotCue,
                audio::FramePos(frame),
                0.0,
                slot,
                label,
                bg::kStartColor));
    };
    // only the auto start marker → not a ONE, not the hotcue-1 default
    bg::Resolved r = bg::resolve(nullptr,
            {cue(0, kStart + 3 * kBeatFrames, sc::startMarkerLabel())},
            QString(),
            pBeats);
    EXPECT_EQ(bg::Source::FirstBeat, r.source);
    // his first own marker (pad 2) with the soft ONE the shift kept → the ONE
    bg::Row soft;
    soft.ones = {kStart + 8 * kBeatFrames};
    soft.onesSoft = true;
    r = bg::resolve(&soft,
            {cue(0, kStart + 3 * kBeatFrames, sc::startMarkerLabel()),
                    cue(1, kStart + 8 * kBeatFrames, QString())},
            QString(),
            pBeats);
    EXPECT_EQ(bg::Source::Soft, r.source);
    ASSERT_EQ(1, r.ones.size());
    EXPECT_DOUBLE_EQ(kStart + 8 * kBeatFrames, r.ones.first().value());
    // checked (◌ gone) it is a normal start marker = a phrase ONE
    r = bg::resolve(nullptr,
            {cue(0, kStart + 4 * kBeatFrames, bg::kStartMarker)},
            QString(),
            pBeats);
    EXPECT_EQ(bg::Source::Explicit, r.source);
}

TEST(StartCueTest, SoftOneKeptUnlessExplicitOnesExist) {
    const auto row = bg::rowWithSoftOne(nullptr, audio::FramePos(500.0));
    ASSERT_TRUE(row);
    EXPECT_TRUE(row->onesSoft);
    EXPECT_EQ(QList<double>{500.0}, row->ones);
    bg::Row approved;
    approved.approved = true;
    approved.gridSig = QStringLiteral("abc");
    const auto kept = bg::rowWithSoftOne(&approved, audio::FramePos(500.0));
    ASSERT_TRUE(kept);
    EXPECT_TRUE(kept->approved); // approval kept: same ONE beat, same fingerprint
    bg::Row explicitRow;
    explicitRow.ones = {900.0};
    EXPECT_FALSE(bg::rowWithSoftOne(&explicitRow, audio::FramePos(500.0)));
    EXPECT_FALSE(bg::rowWithSoftOne(&*row, audio::FramePos(500.0))); // no change
}

TEST(StartCueTest, ToDoSmartPlaylistFindsUncheckedStartMarkers) {
    CueRuleFilterNode::Rule rule;
    ASSERT_TRUE(CueRuleFilterNode::parseRule(QStringLiteral("starttodo"), &rule));
    const CueRuleFilterNode node(rule);
    const TrackPointer pTrack = analysedTrack();
    sc::applyToTrack(*pTrack);
    EXPECT_TRUE(node.match(pTrack));
    // checked → off the to-do list
    pTrack->findHotcueByIndex(0)->setLabel(bg::kStartMarker);
    EXPECT_FALSE(node.match(pTrack));
    EXPECT_TRUE(node.toSql().contains(QStringLiteral("hotcue=0")));
}
