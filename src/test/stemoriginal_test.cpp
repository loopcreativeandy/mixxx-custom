#include "library/stemoriginal.h"

#include <gtest/gtest.h>

#include <QColor>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QTemporaryDir>
#include <QString>

#include "library/coverart.h"
#include "library/dao/playlistdao.h"
#include "library/playlisttablemodel.h"
#include "library/stemaudioalign.h"
#include "library/trackcollection.h"
#include "library/trackcollectionmanager.h"
#include "sources/soundsourceproxy.h"
#include "test/librarytest.h"
#include "test/playerinfofortest.h"
#include "track/bargrid.h"
#include "track/beats.h"
#include "track/cue.h"
#include "track/keyfactory.h"
#include "track/track.h"
#include "util/color/predefinedcolorpalettes.h"

namespace {

constexpr auto kOriginalLocation = "/music/library/Artist - Title.mp3";
constexpr auto kStemLocation = "/music/stems/Artist - Title.stem.m4a";

TrackPointer newTrack(const QString& location, int sampleRate) {
    TrackPointer pTrack = Track::newTemporary(location);
    pTrack->setAudioProperties(
            mixxx::audio::ChannelCount(2),
            mixxx::audio::SampleRate(sampleRate),
            mixxx::audio::Bitrate(320),
            mixxx::Duration::fromSeconds(180));
    return pTrack;
}

class StemOriginalTest : public testing::Test {
  protected:
    StemOriginalTest()
            : m_pOriginal(newTrack(kOriginalLocation, 44100)),
              m_pStem(newTrack(kStemLocation, 44100)) {
    }

    TrackPointer m_pOriginal;
    TrackPointer m_pStem;
};

TEST_F(StemOriginalTest, detectsStemFiles) {
    EXPECT_TRUE(mixxx::stemoriginal::isStemFileLocation(kStemLocation));
    EXPECT_TRUE(mixxx::stemoriginal::isStemFileLocation("/a/b.stem.mp4"));
    // The suffix check must not care about case
    EXPECT_TRUE(mixxx::stemoriginal::isStemFileLocation("/a/b.STEM.M4A"));
    EXPECT_FALSE(mixxx::stemoriginal::isStemFileLocation(kOriginalLocation));
    // A regular m4a is not a stem file
    EXPECT_FALSE(mixxx::stemoriginal::isStemFileLocation("/a/b.m4a"));
    EXPECT_FALSE(mixxx::stemoriginal::isStemFileLocation("/a/stem.mp3"));
}

TEST_F(StemOriginalTest, stripsStemSuffix) {
    EXPECT_EQ(QStringLiteral("Artist - Title"),
            mixxx::stemoriginal::stemBaseName(kStemLocation));
    EXPECT_EQ(QStringLiteral("Mira Solenne, Teo Varga - Luna Quieta"),
            mixxx::stemoriginal::stemBaseName(
                    "/m/Mira Solenne, Teo Varga - Luna Quieta.stem.m4a"));
    // Dots inside the name survive
    EXPECT_EQ(QStringLiteral("Mr. X - Feat. Y"),
            mixxx::stemoriginal::stemBaseName("/m/Mr. X - Feat. Y.stem.mp4"));
    EXPECT_TRUE(mixxx::stemoriginal::stemBaseName(kOriginalLocation).isEmpty());
}

TEST_F(StemOriginalTest, onlyHotcuesAndLoopsCountAsUserCueData) {
    EXPECT_FALSE(mixxx::stemoriginal::hasUserCueData(*m_pStem));

    // Analyzer-generated cues are recreated on the next analysis and must not
    // trigger the overwrite warning.
    m_pStem->createAndAddCue(mixxx::CueType::MainCue,
            Cue::kNoHotCue,
            mixxx::audio::FramePos(1000),
            mixxx::audio::FramePos());
    m_pStem->createAndAddCue(mixxx::CueType::Intro,
            Cue::kNoHotCue,
            mixxx::audio::FramePos(1000),
            mixxx::audio::FramePos(2000));
    m_pStem->createAndAddCue(mixxx::CueType::N60dBSound,
            Cue::kNoHotCue,
            mixxx::audio::FramePos(500),
            mixxx::audio::FramePos(90000));
    EXPECT_FALSE(mixxx::stemoriginal::hasUserCueData(*m_pStem));

    m_pStem->createAndAddCue(mixxx::CueType::HotCue,
            0,
            mixxx::audio::FramePos(4000),
            mixxx::audio::FramePos());
    EXPECT_TRUE(mixxx::stemoriginal::hasUserCueData(*m_pStem));
}

TEST_F(StemOriginalTest, savedLoopCountsAsUserCueData) {
    m_pStem->createAndAddCue(mixxx::CueType::Loop,
            2,
            mixxx::audio::FramePos(4000),
            mixxx::audio::FramePos(8000));
    EXPECT_TRUE(mixxx::stemoriginal::hasUserCueData(*m_pStem));
}

TEST_F(StemOriginalTest, copiesCuesAtSameSampleRate) {
    m_pOriginal->createAndAddCue(mixxx::CueType::HotCue,
            3,
            mixxx::audio::FramePos(44100),
            mixxx::audio::FramePos(),
            mixxx::RgbColor(0xFF0000));
    const CuePointer pSourceLoop = m_pOriginal->createAndAddCue(mixxx::CueType::Loop,
            1,
            mixxx::audio::FramePos(88200),
            mixxx::audio::FramePos(132300));
    pSourceLoop->setLabel(QStringLiteral("drop"));

    // The stem track has a stale hot cue that must be gone afterwards
    m_pStem->createAndAddCue(mixxx::CueType::HotCue,
            7,
            mixxx::audio::FramePos(12345),
            mixxx::audio::FramePos());

    const auto result = mixxx::stemoriginal::importFromOriginal(*m_pStem, *m_pOriginal);
    EXPECT_EQ(2, result.cuesCopied);
    EXPECT_EQ(2, m_pStem->getCuePoints().size());
    EXPECT_EQ(nullptr, m_pStem->findHotcueByIndex(7));

    const CuePointer pHotcue = m_pStem->findHotcueByIndex(3);
    ASSERT_NE(nullptr, pHotcue);
    EXPECT_DOUBLE_EQ(44100, pHotcue->getPosition().value());
    EXPECT_EQ(mixxx::RgbColor(0xFF0000), pHotcue->getColor());

    const CuePointer pLoop = m_pStem->findHotcueByIndex(1);
    ASSERT_NE(nullptr, pLoop);
    EXPECT_EQ(mixxx::CueType::Loop, pLoop->getType());
    EXPECT_DOUBLE_EQ(88200, pLoop->getPosition().value());
    EXPECT_DOUBLE_EQ(132300, pLoop->getEndPosition().value());
    EXPECT_EQ(QStringLiteral("drop"), pLoop->getLabel());
}

TEST_F(StemOriginalTest, convertsCuePositionsBetweenSampleRates) {
    // Same music, different encoder settings: the stem file runs at 48 kHz
    TrackPointer pStem48 = newTrack(kStemLocation, 48000);
    m_pOriginal->createAndAddCue(mixxx::CueType::HotCue,
            0,
            mixxx::audio::FramePos(44100), // 1.0 s
            mixxx::audio::FramePos());

    mixxx::stemoriginal::importFromOriginal(*pStem48, *m_pOriginal);

    const CuePointer pHotcue = pStem48->findHotcueByIndex(0);
    ASSERT_NE(nullptr, pHotcue);
    // 1.0 s at 48 kHz
    EXPECT_NEAR(48000, pHotcue->getPosition().value(), 1);
}

TEST_F(StemOriginalTest, copiesBeatGridAndBpm) {
    const auto pBeats = mixxx::Beats::fromConstTempo(
            mixxx::audio::SampleRate(44100),
            mixxx::audio::FramePos(11025),
            mixxx::Bpm(128));
    ASSERT_TRUE(m_pOriginal->trySetBeats(pBeats));

    const auto result = mixxx::stemoriginal::importFromOriginal(*m_pStem, *m_pOriginal);
    EXPECT_TRUE(result.beatsCopied);

    const mixxx::BeatsPointer pStemBeats = m_pStem->getBeats();
    ASSERT_NE(nullptr, pStemBeats);
    EXPECT_DOUBLE_EQ(128, m_pStem->getBpm());
    EXPECT_DOUBLE_EQ(11025, pStemBeats->firstBeat().value());
}

TEST_F(StemOriginalTest, scalesBeatGridBetweenSampleRates) {
    TrackPointer pStem48 = newTrack(kStemLocation, 48000);
    const auto pBeats = mixxx::Beats::fromConstTempo(
            mixxx::audio::SampleRate(44100),
            mixxx::audio::FramePos(44100), // 1.0 s
            mixxx::Bpm(128));
    ASSERT_TRUE(m_pOriginal->trySetBeats(pBeats));

    mixxx::stemoriginal::importFromOriginal(*pStem48, *m_pOriginal);

    const mixxx::BeatsPointer pStemBeats = pStem48->getBeats();
    ASSERT_NE(nullptr, pStemBeats);
    // The tempo is a wall clock property and must not change with the rate
    EXPECT_DOUBLE_EQ(128, pStem48->getBpm());
    EXPECT_EQ(mixxx::audio::SampleRate(48000), pStemBeats->getSampleRate());
    // The anchor stays at 1.0 s, now expressed in 48 kHz frames
    EXPECT_NEAR(48000, pStemBeats->getLastMarkerPosition().value(), 1);
    // ... and so does the first beat of the track (0.0625 s in both files)
    EXPECT_NEAR(0.0625,
            pStemBeats->firstBeat().value() / 48000.0,
            0.0001);
    EXPECT_NEAR(0.0625,
            m_pOriginal->getBeats()->firstBeat().value() / 44100.0,
            0.0001);
}

TEST_F(StemOriginalTest, aLockedBpmOnTheStemDoesNotBlockTheImport) {
    const auto pBeats = mixxx::Beats::fromConstTempo(
            mixxx::audio::SampleRate(44100),
            mixxx::audio::FramePos(11025),
            mixxx::Bpm(128));
    ASSERT_TRUE(m_pOriginal->trySetBeats(pBeats));
    m_pStem->setBpmLocked(true);

    const auto result = mixxx::stemoriginal::importFromOriginal(*m_pStem, *m_pOriginal);
    EXPECT_TRUE(result.beatsCopied);
    EXPECT_DOUBLE_EQ(128, m_pStem->getBpm());
    // The original was not locked, so the stem must not stay locked either
    EXPECT_FALSE(m_pStem->isBpmLocked());
}

TEST_F(StemOriginalTest, adoptsTheBpmLockOfTheOriginal) {
    const auto pBeats = mixxx::Beats::fromConstTempo(
            mixxx::audio::SampleRate(44100),
            mixxx::audio::FramePos(11025),
            mixxx::Bpm(128));
    ASSERT_TRUE(m_pOriginal->trySetBeats(pBeats));
    m_pOriginal->setBpmLocked(true);

    mixxx::stemoriginal::importFromOriginal(*m_pStem, *m_pOriginal);
    EXPECT_TRUE(m_pStem->isBpmLocked());
    EXPECT_DOUBLE_EQ(128, m_pStem->getBpm());
}

// IDEA-36: Andy's grid on either half of a stem/original pair reaches the
// other half, moved by the audio offset between the two files.
TEST_F(StemOriginalTest, gridFollowsFromStemToOriginalMinusTheCodecDelay) {
    // Andy fixed the grid on the stem: 170 BPM (the original said 85).
    ASSERT_TRUE(m_pStem->trySetBeats(mixxx::Beats::fromConstTempo(
            mixxx::audio::SampleRate(44100),
            mixxx::audio::FramePos(44100 + 4410), // 1.1 s
            mixxx::Bpm(170))));
    ASSERT_TRUE(m_pOriginal->trySetBeats(mixxx::Beats::fromConstTempo(
            mixxx::audio::SampleRate(44100),
            mixxx::audio::FramePos(30000),
            mixxx::Bpm(85))));
    m_pOriginal->setBpmLocked(true); // a lock on the target must not block it

    // The stem's audio is 0.1 s later -> on the original everything is 0.1 s earlier.
    const auto result = mixxx::stemoriginal::copyGridToCounterpart(
            *m_pOriginal, *m_pStem, -0.1);
    EXPECT_TRUE(result.beatsCopied);
    EXPECT_DOUBLE_EQ(170, m_pOriginal->getBpm()); // latest wins, also at double
    EXPECT_NEAR(44100, m_pOriginal->getBeats()->getLastMarkerPosition().value(), 1);
    // The stem was not locked, so neither is the original now.
    EXPECT_FALSE(m_pOriginal->isBpmLocked());
}

TEST_F(StemOriginalTest, gridFollowsFromOriginalToStemPlusTheCodecDelay) {
    ASSERT_TRUE(m_pOriginal->trySetBeats(mixxx::Beats::fromConstTempo(
            mixxx::audio::SampleRate(44100),
            mixxx::audio::FramePos(44100),
            mixxx::Bpm(97))));
    m_pOriginal->setBpmLocked(true);
    TrackPointer pStem48 = newTrack(kStemLocation, 48000);

    const auto result = mixxx::stemoriginal::copyGridToCounterpart(
            *pStem48, *m_pOriginal, 0.095);
    EXPECT_TRUE(result.beatsCopied);
    EXPECT_DOUBLE_EQ(97, pStem48->getBpm());
    EXPECT_NEAR(1.095 * 48000, pStem48->getBeats()->getLastMarkerPosition().value(), 1);
    EXPECT_TRUE(pStem48->isBpmLocked());
}

TEST_F(StemOriginalTest, gridCopyLeavesCuesAndTagsAlone) {
    ASSERT_TRUE(m_pOriginal->trySetBpm(mixxx::Bpm(120)));
    m_pOriginal->setComment("original comment");
    m_pStem->setComment("stem comment");
    m_pStem->createAndAddCue(mixxx::CueType::HotCue,
            0,
            mixxx::audio::FramePos(1000),
            mixxx::audio::FramePos());

    const auto result = mixxx::stemoriginal::copyGridToCounterpart(
            *m_pStem, *m_pOriginal, 0.1);
    EXPECT_TRUE(result.beatsCopied);
    EXPECT_DOUBLE_EQ(120, m_pStem->getBpm());
    EXPECT_EQ(1, m_pStem->getCuePoints().size());
    EXPECT_EQ(QStringLiteral("stem comment"), m_pStem->getComment());
}

TEST_F(StemOriginalTest, gridCopyTakesTheKeyAlong) {
    ASSERT_TRUE(m_pStem->trySetBpm(mixxx::Bpm(120)));
    m_pStem->setKeys(KeyFactory::makeBasicKeys(
            mixxx::track::io::key::A_MINOR, mixxx::track::io::key::USER));
    m_pOriginal->setKeys(KeyFactory::makeBasicKeys(
            mixxx::track::io::key::C_MAJOR, mixxx::track::io::key::ANALYZER));

    auto result = mixxx::stemoriginal::copyGridToCounterpart(*m_pOriginal, *m_pStem, -0.1);
    EXPECT_TRUE(result.keyCopied);
    EXPECT_EQ(mixxx::track::io::key::A_MINOR, m_pOriginal->getKeys().getGlobalKey());

    // Without a key on the source the target keeps its own.
    TrackPointer pNoKey = newTrack(kStemLocation, 44100);
    ASSERT_TRUE(pNoKey->trySetBpm(mixxx::Bpm(120)));
    result = mixxx::stemoriginal::copyGridToCounterpart(*m_pOriginal, *pNoKey, -0.1);
    EXPECT_FALSE(result.keyCopied);
    EXPECT_EQ(mixxx::track::io::key::A_MINOR, m_pOriginal->getKeys().getGlobalKey());
}

TEST_F(StemOriginalTest, copiesBpmWithoutABeatGrid) {
    ASSERT_TRUE(m_pOriginal->trySetBpm(mixxx::Bpm(96)));

    const auto result = mixxx::stemoriginal::importFromOriginal(*m_pStem, *m_pOriginal);
    EXPECT_TRUE(result.bpmCopied);
    EXPECT_DOUBLE_EQ(96, m_pStem->getBpm());
}

// AnalyzerBeats::shouldAnalyze() re-analyzes any grid whose sub version is
// empty and whose first beat sits at frame 0 - that is its "this came from the
// metadata BPM tag" heuristic. Most of Andy's originals carry exactly that
// grid, so an import that passes it straight through gives the stem track a
// re-analysis on every single load.
TEST_F(StemOriginalTest, theImportedGridIsNotReanalyzedOnEveryLoad) {
    const auto pBeats = mixxx::Beats::fromConstTempo(
            mixxx::audio::SampleRate(44100),
            mixxx::audio::kStartFramePos,
            mixxx::Bpm(84));
    ASSERT_TRUE(pBeats->getSubVersion().isEmpty());
    ASSERT_TRUE(m_pOriginal->trySetBeats(pBeats));

    mixxx::stemoriginal::importFromOriginal(*m_pStem, *m_pOriginal);

    const mixxx::BeatsPointer pStemBeats = m_pStem->getBeats();
    ASSERT_NE(nullptr, pStemBeats);
    EXPECT_FALSE(pStemBeats->getSubVersion().isEmpty());
    EXPECT_DOUBLE_EQ(84, m_pStem->getBpm());
}

// Same trap on the path that only has a tempo number to go on. A constant grid
// always has a beat within the first beat length of the start, so the first
// beat cannot be kept off frame 0 - the sub version is what defuses the
// heuristic.
TEST_F(StemOriginalTest, theCopiedBpmAloneIsNotReanalyzedOnEveryLoad) {
    ASSERT_TRUE(m_pOriginal->trySetBpm(mixxx::Bpm(96)));

    mixxx::stemoriginal::importFromOriginal(*m_pStem, *m_pOriginal);

    const mixxx::BeatsPointer pStemBeats = m_pStem->getBeats();
    ASSERT_NE(nullptr, pStemBeats);
    EXPECT_FALSE(pStemBeats->getSubVersion().isEmpty());
    EXPECT_DOUBLE_EQ(96, m_pStem->getBpm());
}

// --- Codec delay compensation -------------------------------------------
//
// A stem file is decoded from its original and re-encoded, which puts a codec
// delay of some tens of milliseconds in front of the audio (measured at 95 and
// 99 ms across a real library). Every cue of the original is that much too
// early for the stem file. The stem's own analyzed beat grid carries the same
// delay, so the offset between the two grids is the correction.

namespace {

// 94.9 ms at 44.1 kHz, i.e. the offset measured on Andy's stem files
constexpr double kDelayFrames44k = 4186;

mixxx::BeatsPointer constTempoBeats(int sampleRate, double firstBeatFrame, double bpm) {
    return mixxx::Beats::fromConstTempo(
            mixxx::audio::SampleRate(sampleRate),
            mixxx::audio::FramePos(firstBeatFrame),
            mixxx::Bpm(bpm));
}

} // anonymous namespace

TEST_F(StemOriginalTest, alignsCuePositionsToTheStemsOwnBeatGrid) {
    // 120 BPM at 44.1 kHz: one beat is 22050 frames
    ASSERT_TRUE(m_pOriginal->trySetBeats(constTempoBeats(44100, 0, 120)));
    ASSERT_TRUE(m_pStem->trySetBeats(constTempoBeats(44100, kDelayFrames44k, 120)));

    // A hot cue right on the fifth beat of the original
    m_pOriginal->createAndAddCue(mixxx::CueType::HotCue,
            1,
            mixxx::audio::FramePos(4 * 22050),
            mixxx::audio::FramePos());

    const auto result = mixxx::stemoriginal::importFromOriginal(*m_pStem, *m_pOriginal);
    EXPECT_TRUE(result.alignedToTargetGrid);
    EXPECT_FALSE(result.alignmentUnavailable);
    EXPECT_NEAR(94.9, result.alignmentShiftMillis, 0.1);
    // The stem's own grid is the reference and must survive the import
    EXPECT_FALSE(result.beatsCopied);

    const CuePointer pHotcue = m_pStem->findHotcueByIndex(1);
    ASSERT_NE(nullptr, pHotcue);
    EXPECT_NEAR(4 * 22050 + kDelayFrames44k, pHotcue->getPosition().value(), 2);

    const mixxx::BeatsPointer pStemBeats = m_pStem->getBeats();
    ASSERT_NE(nullptr, pStemBeats);
    EXPECT_DOUBLE_EQ(kDelayFrames44k, pStemBeats->firstBeat().value());
}

TEST_F(StemOriginalTest, keepsTheDistanceOfCuesThatAreNotOnABeat) {
    ASSERT_TRUE(m_pOriginal->trySetBeats(constTempoBeats(44100, 0, 120)));
    ASSERT_TRUE(m_pStem->trySetBeats(constTempoBeats(44100, kDelayFrames44k, 120)));

    // Deliberately 1000 frames behind the fifth beat
    m_pOriginal->createAndAddCue(mixxx::CueType::HotCue,
            2,
            mixxx::audio::FramePos(4 * 22050 + 1000),
            mixxx::audio::FramePos());

    mixxx::stemoriginal::importFromOriginal(*m_pStem, *m_pOriginal);

    const CuePointer pHotcue = m_pStem->findHotcueByIndex(2);
    ASSERT_NE(nullptr, pHotcue);
    // Shifted by the codec delay, not snapped onto the beat
    EXPECT_NEAR(4 * 22050 + 1000 + kDelayFrames44k, pHotcue->getPosition().value(), 2);
}

TEST_F(StemOriginalTest, movesBothEndsOfASavedLoop) {
    ASSERT_TRUE(m_pOriginal->trySetBeats(constTempoBeats(44100, 0, 120)));
    ASSERT_TRUE(m_pStem->trySetBeats(constTempoBeats(44100, kDelayFrames44k, 120)));

    m_pOriginal->createAndAddCue(mixxx::CueType::Loop,
            0,
            mixxx::audio::FramePos(4 * 22050),
            mixxx::audio::FramePos(8 * 22050));

    mixxx::stemoriginal::importFromOriginal(*m_pStem, *m_pOriginal);

    const CuePointer pLoop = m_pStem->findHotcueByIndex(0);
    ASSERT_NE(nullptr, pLoop);
    EXPECT_NEAR(4 * 22050 + kDelayFrames44k, pLoop->getPosition().value(), 2);
    EXPECT_NEAR(8 * 22050 + kDelayFrames44k, pLoop->getEndPosition().value(), 2);
}

TEST_F(StemOriginalTest, alignsWhenTheStemWasAnalyzedAtDoubleTempo) {
    // The analyzer regularly picks the double or half tempo for a stem file.
    // The grids still describe the same beats, so the offset is still valid.
    ASSERT_TRUE(m_pOriginal->trySetBeats(constTempoBeats(44100, 0, 120)));
    ASSERT_TRUE(m_pStem->trySetBeats(constTempoBeats(44100, kDelayFrames44k, 240)));

    m_pOriginal->createAndAddCue(mixxx::CueType::HotCue,
            1,
            mixxx::audio::FramePos(4 * 22050),
            mixxx::audio::FramePos());

    const auto result = mixxx::stemoriginal::importFromOriginal(*m_pStem, *m_pOriginal);
    EXPECT_TRUE(result.alignedToTargetGrid);

    const CuePointer pHotcue = m_pStem->findHotcueByIndex(1);
    ASSERT_NE(nullptr, pHotcue);
    EXPECT_NEAR(4 * 22050 + kDelayFrames44k, pHotcue->getPosition().value(), 2);
    // The tempo number follows the original, so the double-tempo reading is
    // corrected. Every beat of the original is still a beat of the stem: the
    // re-tempoed grid is anchored on a beat that both grids share, never on one
    // of the in-between beats of the double-tempo reading.
    EXPECT_DOUBLE_EQ(120, m_pStem->getBpm());
    const mixxx::BeatsPointer pStemBeats = m_pStem->getBeats();
    ASSERT_NE(nullptr, pStemBeats);
    EXPECT_NEAR(kDelayFrames44k,
            pStemBeats->findClosestBeat(mixxx::audio::FramePos(kDelayFrames44k)).value(),
            2);
}

TEST_F(StemOriginalTest, adoptsTheOriginalsHandCorrectedBpmWithoutMovingTheGrid) {
    // What Andy actually does: the analyzer read 127.98 for the stem file, he
    // corrected the original to a round 128 by hand.
    ASSERT_TRUE(m_pOriginal->trySetBeats(constTempoBeats(44100, 0, 128)));
    ASSERT_TRUE(m_pStem->trySetBeats(constTempoBeats(44100, kDelayFrames44k, 127.98)));

    const double beatFrames128 = 60.0 * 44100 / 128.0;
    m_pOriginal->createAndAddCue(mixxx::CueType::HotCue,
            1,
            mixxx::audio::FramePos(4 * beatFrames128),
            mixxx::audio::FramePos());

    const auto result = mixxx::stemoriginal::importFromOriginal(*m_pStem, *m_pOriginal);
    EXPECT_TRUE(result.alignedToTargetGrid);
    // The grid was not copied from the original, only its tempo was adopted
    EXPECT_FALSE(result.beatsCopied);
    EXPECT_TRUE(result.bpmCopied);
    EXPECT_DOUBLE_EQ(128, result.bpmAdopted);
    // Exactly the original's number, not a rounded or averaged version of it
    EXPECT_DOUBLE_EQ(128, m_pStem->getBpm());

    // The phase still belongs to the stem file: its first beat sits at the
    // codec delay, not at zero like the original's.
    const mixxx::BeatsPointer pStemBeats = m_pStem->getBeats();
    ASSERT_NE(nullptr, pStemBeats);
    EXPECT_NEAR(kDelayFrames44k,
            pStemBeats->findClosestBeat(mixxx::audio::FramePos(kDelayFrames44k)).value(),
            2);

    // And the cue correction happened as before
    const CuePointer pHotcue = m_pStem->findHotcueByIndex(1);
    ASSERT_NE(nullptr, pHotcue);
    EXPECT_NEAR(4 * beatFrames128 + kDelayFrames44k, pHotcue->getPosition().value(), 2);
}

TEST_F(StemOriginalTest, reportsAMatchingBpmAsAdoptedWithoutTouchingTheGrid) {
    ASSERT_TRUE(m_pOriginal->trySetBeats(constTempoBeats(44100, 0, 120)));
    ASSERT_TRUE(m_pStem->trySetBeats(constTempoBeats(44100, kDelayFrames44k, 120)));
    const mixxx::BeatsPointer pBeatsBefore = m_pStem->getBeats();

    const auto result = mixxx::stemoriginal::importFromOriginal(*m_pStem, *m_pOriginal);
    EXPECT_TRUE(result.bpmCopied);
    EXPECT_DOUBLE_EQ(120, result.bpmAdopted);
    // Same tempo on both sides: the grid object is not even replaced
    EXPECT_EQ(pBeatsBefore, m_pStem->getBeats());
}

TEST_F(StemOriginalTest, adoptsTheOriginalsBpmAcrossSampleRates) {
    TrackPointer pOriginal48 = newTrack(kOriginalLocation, 48000);
    ASSERT_TRUE(pOriginal48->trySetBeats(constTempoBeats(48000, 0, 128)));
    ASSERT_TRUE(m_pStem->trySetBeats(constTempoBeats(44100, kDelayFrames44k, 127.98)));

    const auto result = mixxx::stemoriginal::importFromOriginal(*m_pStem, *pOriginal48);
    EXPECT_TRUE(result.alignedToTargetGrid);
    EXPECT_DOUBLE_EQ(128, m_pStem->getBpm());
    // The new grid belongs to the stem file, so it is built at the stem's rate
    const mixxx::BeatsPointer pStemBeats = m_pStem->getBeats();
    ASSERT_NE(nullptr, pStemBeats);
    EXPECT_EQ(44100, pStemBeats->getSampleRate());
    EXPECT_NEAR(kDelayFrames44k,
            pStemBeats->findClosestBeat(mixxx::audio::FramePos(kDelayFrames44k)).value(),
            2);
}

TEST_F(StemOriginalTest, doesNotAdoptABpmOntoALockedStemTrack) {
    // The import unlocks the target, so a BPM lock must not block the tempo
    // change either - and the source's lock state is what survives.
    ASSERT_TRUE(m_pOriginal->trySetBeats(constTempoBeats(44100, 0, 128)));
    ASSERT_TRUE(m_pStem->trySetBeats(constTempoBeats(44100, kDelayFrames44k, 127.98)));
    m_pStem->setBpmLocked(true);

    const auto result = mixxx::stemoriginal::importFromOriginal(*m_pStem, *m_pOriginal);
    EXPECT_TRUE(result.bpmCopied);
    EXPECT_DOUBLE_EQ(128, m_pStem->getBpm());
    EXPECT_FALSE(m_pStem->isBpmLocked());
}

TEST_F(StemOriginalTest, alignsAcrossSampleRates) {
    // The original is a 48 kHz mp3, the stem file a 44.1 kHz m4a
    TrackPointer pOriginal48 = newTrack(kOriginalLocation, 48000);
    ASSERT_TRUE(pOriginal48->trySetBeats(constTempoBeats(48000, 0, 120)));
    ASSERT_TRUE(m_pStem->trySetBeats(constTempoBeats(44100, kDelayFrames44k, 120)));

    // 2.0 s = the fifth beat at 120 BPM
    pOriginal48->createAndAddCue(mixxx::CueType::HotCue,
            1,
            mixxx::audio::FramePos(96000),
            mixxx::audio::FramePos());

    const auto result = mixxx::stemoriginal::importFromOriginal(*m_pStem, *pOriginal48);
    EXPECT_TRUE(result.alignedToTargetGrid);

    const CuePointer pHotcue = m_pStem->findHotcueByIndex(1);
    ASSERT_NE(nullptr, pHotcue);
    EXPECT_NEAR(2.0 * 44100 + kDelayFrames44k, pHotcue->getPosition().value(), 2);
}

TEST_F(StemOriginalTest, fallsBackToCopyingTheGridWhenTheStemHasNone) {
    ASSERT_TRUE(m_pOriginal->trySetBeats(constTempoBeats(44100, 0, 120)));
    m_pOriginal->createAndAddCue(mixxx::CueType::HotCue,
            1,
            mixxx::audio::FramePos(4 * 22050),
            mixxx::audio::FramePos());

    const auto result = mixxx::stemoriginal::importFromOriginal(*m_pStem, *m_pOriginal);
    EXPECT_FALSE(result.alignedToTargetGrid);
    EXPECT_TRUE(result.alignmentUnavailable);
    EXPECT_TRUE(result.beatsCopied);

    // Nothing is known about the delay, so the cue is copied as it is
    const CuePointer pHotcue = m_pStem->findHotcueByIndex(1);
    ASSERT_NE(nullptr, pHotcue);
    EXPECT_NEAR(4 * 22050, pHotcue->getPosition().value(), 2);
}

TEST_F(StemOriginalTest, doesNotAlignAgainstAnUnrelatedTempo) {
    // 120 vs 100 BPM is not a half/double confusion, so the stem's grid does
    // not describe the same beats and must not be trusted.
    ASSERT_TRUE(m_pOriginal->trySetBeats(constTempoBeats(44100, 0, 120)));
    ASSERT_TRUE(m_pStem->trySetBeats(constTempoBeats(44100, kDelayFrames44k, 100)));

    m_pOriginal->createAndAddCue(mixxx::CueType::HotCue,
            1,
            mixxx::audio::FramePos(4 * 22050),
            mixxx::audio::FramePos());

    const auto result = mixxx::stemoriginal::importFromOriginal(*m_pStem, *m_pOriginal);
    EXPECT_FALSE(result.alignedToTargetGrid);
    EXPECT_TRUE(result.beatsCopied);
    EXPECT_DOUBLE_EQ(120, m_pStem->getBpm());
    const CuePointer pHotcue = m_pStem->findHotcueByIndex(1);
    ASSERT_NE(nullptr, pHotcue);
    EXPECT_NEAR(4 * 22050, pHotcue->getPosition().value(), 2);
}

TEST_F(StemOriginalTest, beatPeriodIsTheDistanceBetweenTwoBeats) {
    const auto pBeats = constTempoBeats(44100, 0, 120);
    EXPECT_NEAR(0.5, mixxx::stemoriginal::beatPeriodSecondsAt(*pBeats, 10.0), 1e-6);
    // Also on a position that is exactly a beat
    EXPECT_NEAR(0.5, mixxx::stemoriginal::beatPeriodSecondsAt(*pBeats, 0.0), 1e-6);
}

TEST_F(StemOriginalTest, tempoCompatibilityAcceptsWholeMultiplesOnly) {
    const auto pBase = constTempoBeats(44100, 0, 120);
    EXPECT_TRUE(mixxx::stemoriginal::tempoIsCompatible(
            *pBase, *constTempoBeats(44100, 0, 120), 30.0));
    EXPECT_TRUE(mixxx::stemoriginal::tempoIsCompatible(
            *pBase, *constTempoBeats(44100, 0, 240), 30.0));
    EXPECT_TRUE(mixxx::stemoriginal::tempoIsCompatible(
            *pBase, *constTempoBeats(44100, 0, 60), 30.0));
    // Analyzer noise on the same tempo
    EXPECT_TRUE(mixxx::stemoriginal::tempoIsCompatible(
            *pBase, *constTempoBeats(44100, 0, 120.4), 30.0));
    EXPECT_FALSE(mixxx::stemoriginal::tempoIsCompatible(
            *pBase, *constTempoBeats(44100, 0, 100), 30.0));
    EXPECT_FALSE(mixxx::stemoriginal::tempoIsCompatible(
            *pBase, *constTempoBeats(44100, 0, 180), 30.0));
}

TEST_F(StemOriginalTest, gridOffsetIsNeverMoreThanHalfABeat) {
    const auto pSource = constTempoBeats(44100, 0, 120);
    // Grid B sits a whole beat plus the codec delay behind grid A, which is
    // indistinguishable from the delay alone: both grids mark the same beats.
    const auto pTarget = constTempoBeats(44100, 22050 + kDelayFrames44k, 120);
    const auto offset = mixxx::stemoriginal::beatGridTimeOffsetSeconds(
            *pSource, *pTarget, 30.0);
    ASSERT_TRUE(offset.has_value());
    EXPECT_NEAR(kDelayFrames44k / 44100.0, *offset, 1e-6);
}

TEST_F(StemOriginalTest, copiesDescriptiveMetadata) {
    m_pOriginal->setTitle(QStringLiteral("Luna Quieta"));
    m_pOriginal->setArtist(QStringLiteral("Mira Solenne, Teo Varga"));
    m_pOriginal->setAlbum(QStringLiteral("Some Album"));
    m_pOriginal->setAlbumArtist(QStringLiteral("Mira Solenne"));
    m_pOriginal->updateGenre(QStringLiteral("Zouk"));
    m_pOriginal->setComposer(QStringLiteral("Composer"));
    // Andy's DJ tag codes live in grouping and comment
    m_pOriginal->setGrouping(QStringLiteral("32122"));
    m_pOriginal->setComment(QStringLiteral("123\xF0\x9F\xA6\x9E""energy"));
    m_pOriginal->setYear(QStringLiteral("2024"));
    m_pOriginal->setTrackNumber(QStringLiteral("3"));
    m_pOriginal->setTrackTotal(QStringLiteral("12"));
    m_pOriginal->setColor(mixxx::RgbColor::optional(0x00FF00));
    m_pOriginal->setRating(4);

    m_pStem->setGrouping(QStringLiteral("stale"));
    m_pStem->setRating(1);
    // Not kStemLocation: Track normalizes the path, which on Windows prepends
    // the drive letter of the working directory.
    const QString stemLocation = m_pStem->getLocation();

    mixxx::stemoriginal::importFromOriginal(*m_pStem, *m_pOriginal);

    EXPECT_EQ(QStringLiteral("Luna Quieta"), m_pStem->getTitle());
    EXPECT_EQ(QStringLiteral("Mira Solenne, Teo Varga"), m_pStem->getArtist());
    EXPECT_EQ(QStringLiteral("Some Album"), m_pStem->getAlbum());
    EXPECT_EQ(QStringLiteral("Mira Solenne"), m_pStem->getAlbumArtist());
    EXPECT_EQ(QStringLiteral("Zouk"), m_pStem->getGenre());
    EXPECT_EQ(QStringLiteral("Composer"), m_pStem->getComposer());
    EXPECT_EQ(QStringLiteral("32122"), m_pStem->getGrouping());
    EXPECT_EQ(QStringLiteral("123\xF0\x9F\xA6\x9E""energy"), m_pStem->getComment());
    EXPECT_EQ(QStringLiteral("2024"), m_pStem->getYear());
    EXPECT_EQ(QStringLiteral("3"), m_pStem->getTrackNumber());
    EXPECT_EQ(QStringLiteral("12"), m_pStem->getTrackTotal());
    EXPECT_EQ(mixxx::RgbColor::optional(0x00FF00), m_pStem->getColor());
    EXPECT_EQ(4, m_pStem->getRating());

    // The stem file keeps its own location
    EXPECT_EQ(stemLocation, m_pStem->getLocation());
}

} // anonymous namespace

/// Exercises the actual library lookup against a real (temporary) database.
class StemOriginalDbTest : public LibraryTest {
  protected:
    PlayerInfoForTest m_playerInfo;

    struct LibraryEntry {
        TrackId trackId;
        TrackPointer pTrack;
    };

    /// Inserts a library row for a track. `subDir` and `fileName` are relative
    /// to the temp dir; the files do not need to exist. Written straight to
    /// the database because the lookup under test is a plain SQL query and
    /// TrackCollection::addTrack() is not accessible from here.
    LibraryEntry addTrack(const QString& subDir,
            const QString& fileName,
            const QString& artist = QString(),
            const QString& title = QString(),
            bool withBeats = false) {
        const QString directory = QDir::tempPath() + QChar('/') + subDir;
        const QString location = directory + QChar('/') + fileName;

        QSqlQuery locationQuery(dbConnection());
        locationQuery.prepare(QStringLiteral(
                "INSERT INTO track_locations "
                "(location, filename, directory, filesize, fs_deleted, "
                "needs_verification) "
                "VALUES (:location, :filename, :directory, 1, 0, 0)"));
        locationQuery.bindValue(":location", location);
        locationQuery.bindValue(":filename", fileName);
        locationQuery.bindValue(":directory", directory);
        EXPECT_TRUE(locationQuery.exec()) << locationQuery.lastError().text().toStdString();
        const QVariant locationId = locationQuery.lastInsertId();

        QSqlQuery libraryQuery(dbConnection());
        libraryQuery.prepare(QStringLiteral(
                "INSERT INTO library (artist, title, location, duration, "
                "mixxx_deleted, beats) "
                "VALUES (:artist, :title, :location, 180, 0, :beats)"));
        libraryQuery.bindValue(":artist", artist);
        libraryQuery.bindValue(":title", title);
        libraryQuery.bindValue(":location", locationId);
        libraryQuery.bindValue(":beats",
                withBeats ? QVariant(QByteArray("beatgrid")) : QVariant());
        EXPECT_TRUE(libraryQuery.exec()) << libraryQuery.lastError().text().toStdString();

        TrackPointer pTrack = Track::newTemporary(location);
        pTrack->setArtist(artist);
        pTrack->setTitle(title);
        return LibraryEntry{TrackId(libraryQuery.lastInsertId()), pTrack};
    }

    TrackId findOriginalOf(const Track& stemTrack) {
        return mixxx::stemoriginal::findOriginalTrackId(dbConnection(), stemTrack);
    }
};

TEST_F(StemOriginalDbTest, findsTheOriginalByFileBaseName) {
    const LibraryEntry original = addTrack(
            QStringLiteral("library"), QStringLiteral("Artist - Title.mp3"));
    // A decoy with a different name
    addTrack(QStringLiteral("library"), QStringLiteral("Artist - Other.mp3"));
    const LibraryEntry stem = addTrack(
            QStringLiteral("stems"), QStringLiteral("Artist - Title.stem.m4a"));

    EXPECT_EQ(original.trackId, findOriginalOf(*stem.pTrack));
}

TEST_F(StemOriginalDbTest, neverReturnsAnotherStemFile) {
    // Two stem files of the same track, no ordinary file anywhere
    const LibraryEntry stem = addTrack(
            QStringLiteral("stems"), QStringLiteral("Artist - Title.stem.m4a"));
    addTrack(QStringLiteral("stems2"), QStringLiteral("Artist - Title.stem.mp4"));

    EXPECT_FALSE(findOriginalOf(*stem.pTrack).isValid());
}

TEST_F(StemOriginalDbTest, prefersTheAnalyzedCandidate) {
    // Andy keeps backup copies; the one he works with is the analyzed one.
    // The un-analyzed copy is added first so it has the lower track id.
    addTrack(QStringLiteral("backup"), QStringLiteral("Artist - Title.mp3"));
    const LibraryEntry analyzed = addTrack(QStringLiteral("library"),
            QStringLiteral("Artist - Title.flac"),
            QString(),
            QString(),
            true);
    const LibraryEntry stem = addTrack(
            QStringLiteral("stems"), QStringLiteral("Artist - Title.stem.m4a"));

    EXPECT_EQ(analyzed.trackId, findOriginalOf(*stem.pTrack));
}

TEST_F(StemOriginalDbTest, fallsBackToArtistAndTitle) {
    // The original was renamed after the stems had been extracted
    const LibraryEntry original = addTrack(QStringLiteral("library"),
            QStringLiteral("01 - renamed.mp3"),
            QStringLiteral("Kemi Ardent"),
            QStringLiteral("Full Stops"));
    const LibraryEntry stem = addTrack(QStringLiteral("stems"),
            QStringLiteral("Kemi Ardent - Full Stops.stem.m4a"),
            QStringLiteral("Kemi Ardent"),
            QStringLiteral("Full Stops"));

    EXPECT_EQ(original.trackId, findOriginalOf(*stem.pTrack));
}

TEST_F(StemOriginalDbTest, returnsNothingForANonStemTrack) {
    addTrack(QStringLiteral("library"), QStringLiteral("Artist - Title.mp3"));
    const LibraryEntry regular = addTrack(
            QStringLiteral("other"), QStringLiteral("Artist - Title.flac"));

    EXPECT_FALSE(findOriginalOf(*regular.pTrack).isValid());
}

TEST_F(StemOriginalDbTest, findsTheStemOfARegularTrack) {
    const LibraryEntry regular = addTrack(
            QStringLiteral("library"), QStringLiteral("Artist - Title.mp3"));
    const LibraryEntry stem = addTrack(
            QStringLiteral("stems"), QStringLiteral("Artist - Title.stem.m4a"));
    // A stem file of a different track must not be picked
    addTrack(QStringLiteral("stems"), QStringLiteral("Artist - Other.stem.m4a"));

    EXPECT_EQ(stem.trackId,
            mixxx::stemoriginal::findCounterpartTrackId(dbConnection(),
                    *regular.pTrack,
                    mixxx::stemoriginal::Counterpart::Stem));
}

TEST_F(StemOriginalDbTest, findsTheStemByArtistAndTitle) {
    const LibraryEntry regular = addTrack(QStringLiteral("library"),
            QStringLiteral("01 - renamed.mp3"),
            QStringLiteral("Kemi Ardent"),
            QStringLiteral("Full Stops"));
    const LibraryEntry stem = addTrack(QStringLiteral("stems"),
            QStringLiteral("Kemi Ardent - Full Stops.stem.m4a"),
            QStringLiteral("Kemi Ardent"),
            QStringLiteral("Full Stops"));

    EXPECT_EQ(stem.trackId,
            mixxx::stemoriginal::findCounterpartTrackId(dbConnection(),
                    *regular.pTrack,
                    mixxx::stemoriginal::Counterpart::Stem));
}

TEST_F(StemOriginalDbTest, aTrackIsNeverItsOwnCounterpart) {
    // Asking a stem file for a stem file (or a regular file for a regular
    // file) must come up empty instead of returning a same-named sibling.
    const LibraryEntry stem = addTrack(
            QStringLiteral("stems"), QStringLiteral("Artist - Title.stem.m4a"));
    const LibraryEntry regular = addTrack(
            QStringLiteral("library"), QStringLiteral("Artist - Title.mp3"));

    EXPECT_FALSE(mixxx::stemoriginal::findCounterpartTrackId(dbConnection(),
            *stem.pTrack,
            mixxx::stemoriginal::Counterpart::Stem)
                         .isValid());
    EXPECT_FALSE(mixxx::stemoriginal::findCounterpartTrackId(dbConnection(),
            *regular.pTrack,
            mixxx::stemoriginal::Counterpart::Original)
                         .isValid());
}

TEST_F(StemOriginalDbTest, returnsNothingWhenTheStemIsMissing) {
    const LibraryEntry regular = addTrack(QStringLiteral("library"),
            QStringLiteral("Nobody - Nothing.mp3"),
            QStringLiteral("Nobody"),
            QStringLiteral("Nothing"));

    EXPECT_FALSE(mixxx::stemoriginal::findCounterpartTrackId(dbConnection(),
            *regular.pTrack,
            mixxx::stemoriginal::Counterpart::Stem)
                         .isValid());
}

TEST_F(StemOriginalDbTest, returnsNothingWhenTheOriginalIsMissing) {
    const LibraryEntry stem = addTrack(QStringLiteral("stems"),
            QStringLiteral("Nobody - Nothing.stem.m4a"),
            QStringLiteral("Nobody"),
            QStringLiteral("Nothing"));

    EXPECT_FALSE(findOriginalOf(*stem.pTrack).isValid());
}

// The stem extractor only ever pads silence at the front, so the correction a
// codec delay produces is always a small positive shift. Anything negative, or
// far past the usual 50-100 ms, means the grids were matched on the wrong beat
// - Andy asked to be warned about exactly that (2026-08-07).
TEST_F(StemOriginalTest, implausibleAlignmentShiftFlagsNegativeAndOversizedOffsets) {
    using mixxx::stemoriginal::isImplausibleAlignmentShift;

    // The normal band Andy sees on a healthy stem/original pair.
    EXPECT_FALSE(isImplausibleAlignmentShift(50.0));
    EXPECT_FALSE(isImplausibleAlignmentShift(100.0));
    EXPECT_FALSE(isImplausibleAlignmentShift(0.0));
    EXPECT_FALSE(isImplausibleAlignmentShift(
            mixxx::stemoriginal::kMaxPlausibleShiftMillis));

    // Negative: the stem's audio cannot start earlier than the original's.
    EXPECT_TRUE(isImplausibleAlignmentShift(-0.5));
    EXPECT_TRUE(isImplausibleAlignmentShift(-60.0));

    // Too large to be a codec delay.
    EXPECT_TRUE(isImplausibleAlignmentShift(
            mixxx::stemoriginal::kMaxPlausibleShiftMillis + 0.5));
    EXPECT_TRUE(isImplausibleAlignmentShift(250.0));
}

// ---------------------------------------------------------------------------
// Audio offset (CP93). Andy, 2026-09-15: a lot of imported stem tracks were
// still off, because the grid-vs-grid correction goes wrong whenever one of the
// two grids is. The offset is now measured in the audio of both files.

namespace {

/// The same "recording" rendered at `sampleRate`, starting `delaySeconds` late:
/// a sum of sines with a slow envelope plus decaying clicks, so it has both
/// tonal content and transients like music.
std::vector<float> renderRecording(int sampleRate, double delaySeconds, double seconds) {
    struct Partial {
        double frequency;
        double phase;
        double amplitude;
    };
    std::vector<Partial> partials;
    // Fixed pseudo-random sequence so both renderings use the same partials.
    unsigned int state = 12345;
    const auto next = [&state]() {
        state = state * 1103515245u + 12345u;
        return static_cast<double>((state >> 8) & 0xFFFF) / 65535.0;
    };
    for (int i = 0; i < 40; ++i) {
        partials.push_back({40.0 + 4000.0 * next(), 6.283 * next(), 0.02 + 0.03 * next()});
    }
    const auto size = static_cast<std::size_t>(seconds * sampleRate);
    std::vector<float> signal(size, 0.0f);
    for (std::size_t i = 0; i < size; ++i) {
        const double t = static_cast<double>(i) / sampleRate - delaySeconds;
        if (t < 0.0) {
            continue; // The codec delay is silence in front of the audio.
        }
        double value = 0.0;
        const double envelope = 0.6 + 0.4 * std::sin(0.7 * t);
        for (const auto& partial : partials) {
            value += partial.amplitude * std::sin(6.283185307 * partial.frequency * t + partial.phase);
        }
        // A click every 0.5 s (120 BPM)
        const double sinceBeat = std::fmod(t, 0.5);
        value += 0.8 * std::exp(-sinceBeat * 60.0) * std::sin(6.283185307 * 60.0 * sinceBeat);
        signal[i] = static_cast<float>(envelope * value * 0.5);
    }
    return signal;
}

} // anonymous namespace

TEST(StemAudioAlignTest, measuresTheCodecDelayAtTheSameRate) {
    const auto source = renderRecording(44100, 0.0, 10.0);
    const auto target = renderRecording(44100, 0.09907, 10.0);
    const auto offset = mixxx::stemaudioalign::measureOffset(source,
            mixxx::audio::SampleRate(44100),
            target,
            mixxx::audio::SampleRate(44100));
    ASSERT_TRUE(offset.has_value());
    EXPECT_NEAR(99.07, offset->seconds * 1000.0, 0.05);
    EXPECT_GT(offset->correlation, 0.99);
}

TEST(StemAudioAlignTest, measuresTheCodecDelayAcrossSampleRates) {
    const auto source = renderRecording(48000, 0.0, 10.0);
    const auto target = renderRecording(44100, 0.09491, 10.0);
    const auto offset = mixxx::stemaudioalign::measureOffset(source,
            mixxx::audio::SampleRate(48000),
            target,
            mixxx::audio::SampleRate(44100));
    ASSERT_TRUE(offset.has_value());
    EXPECT_NEAR(94.91, offset->seconds * 1000.0, 0.1);
    EXPECT_GT(offset->correlation, 0.9);
}

TEST(StemAudioAlignTest, measuresASmallAndANegativeOffset) {
    const auto source = renderRecording(44100, 0.03, 10.0);
    const auto later = renderRecording(44100, 0.05389, 10.0);
    auto offset = mixxx::stemaudioalign::measureOffset(source,
            mixxx::audio::SampleRate(44100),
            later,
            mixxx::audio::SampleRate(44100));
    ASSERT_TRUE(offset.has_value());
    EXPECT_NEAR(23.89, offset->seconds * 1000.0, 0.05);

    const auto earlier = renderRecording(44100, 0.0, 10.0);
    offset = mixxx::stemaudioalign::measureOffset(source,
            mixxx::audio::SampleRate(44100),
            earlier,
            mixxx::audio::SampleRate(44100));
    ASSERT_TRUE(offset.has_value());
    EXPECT_NEAR(-30.0, offset->seconds * 1000.0, 0.05);
}

TEST(StemAudioAlignTest, refusesADifferentRecording) {
    const auto source = renderRecording(44100, 0.0, 10.0);
    std::vector<float> noise(source.size());
    unsigned int state = 987;
    for (auto& sample : noise) {
        state = state * 1664525u + 1013904223u;
        sample = static_cast<float>(((state >> 9) & 0xFFFF) / 65535.0 - 0.5) * 0.5f;
    }
    EXPECT_FALSE(mixxx::stemaudioalign::measureOffset(source,
                         mixxx::audio::SampleRate(44100),
                         noise,
                         mixxx::audio::SampleRate(44100))
                         .has_value());
}

TEST(StemAudioAlignTest, refusesSilenceAndTooShortSignals) {
    const std::vector<float> silence(44100 * 10, 0.0f);
    EXPECT_FALSE(mixxx::stemaudioalign::measureOffset(silence,
                         mixxx::audio::SampleRate(44100),
                         silence,
                         mixxx::audio::SampleRate(44100))
                         .has_value());
    const auto shortSignal = renderRecording(44100, 0.0, 1.0);
    EXPECT_FALSE(mixxx::stemaudioalign::measureOffset(shortSignal,
                         mixxx::audio::SampleRate(44100),
                         shortSignal,
                         mixxx::audio::SampleRate(44100))
                         .has_value());
}

TEST_F(StemOriginalTest, audioOffsetMovesCuesAndTheOriginalsGridEvenWhenTheStemGridIsWrong) {
    // Original: hand-checked grid at 120 BPM with the first beat at 1 s.
    ASSERT_TRUE(m_pOriginal->trySetBeats(constTempoBeats(44100, 44100, 120)));
    // Stem: analyzed a third of a beat off - the grid comparison would come out
    // negative here, which is Andy's broken case.
    ASSERT_TRUE(m_pStem->trySetBeats(constTempoBeats(44100, 44100 - 7350, 120)));
    m_pOriginal->createAndAddCue(mixxx::CueType::HotCue,
            1,
            mixxx::audio::FramePos(44100 + 4 * 22050),
            mixxx::audio::FramePos());
    m_pOriginal->createAndAddCue(mixxx::CueType::Loop,
            2,
            mixxx::audio::FramePos(88200),
            mixxx::audio::FramePos(88200 + 4 * 22050));

    const auto result = mixxx::stemoriginal::importFromOriginal(
            *m_pStem, *m_pOriginal, 0.09907);
    EXPECT_TRUE(result.alignedToAudio);
    EXPECT_FALSE(result.alignedToTargetGrid);
    EXPECT_FALSE(result.alignmentUnavailable);
    EXPECT_TRUE(result.beatsCopied);
    EXPECT_NEAR(99.07, result.alignmentShiftMillis, 0.001);
    EXPECT_FALSE(mixxx::stemoriginal::isImplausibleAlignmentShift(
            result.alignmentShiftMillis));

    const double delayFrames = 0.09907 * 44100;
    const CuePointer pHotcue = m_pStem->findHotcueByIndex(1);
    ASSERT_NE(nullptr, pHotcue);
    EXPECT_NEAR(44100 + 4 * 22050 + delayFrames, pHotcue->getPosition().value(), 2);
    const CuePointer pLoop = m_pStem->findHotcueByIndex(2);
    ASSERT_NE(nullptr, pLoop);
    EXPECT_NEAR(88200 + delayFrames, pLoop->getPosition().value(), 2);
    EXPECT_NEAR(88200 + 4 * 22050 + delayFrames, pLoop->getEndPosition().value(), 2);

    // The stem's wrong grid is replaced by the original's, moved by the delay.
    const mixxx::BeatsPointer pStemBeats = m_pStem->getBeats();
    ASSERT_NE(nullptr, pStemBeats);
    EXPECT_NEAR(44100 + delayFrames,
            pStemBeats->findClosestBeat(mixxx::audio::FramePos(44100)).value(),
            1);
    EXPECT_DOUBLE_EQ(120.0, m_pStem->getBpm());
}

TEST_F(StemOriginalTest, audioOffsetAcrossSampleRates) {
    m_pOriginal = newTrack(kOriginalLocation, 48000);
    ASSERT_TRUE(m_pOriginal->trySetBeats(constTempoBeats(48000, 48000, 120)));
    m_pOriginal->createAndAddCue(mixxx::CueType::HotCue,
            1,
            mixxx::audio::FramePos(96000),
            mixxx::audio::FramePos());

    const auto result = mixxx::stemoriginal::importFromOriginal(
            *m_pStem, *m_pOriginal, 0.09491);
    EXPECT_TRUE(result.alignedToAudio);
    // 2 s + 94.91 ms at the stem's 44.1 kHz
    const CuePointer pHotcue = m_pStem->findHotcueByIndex(1);
    ASSERT_NE(nullptr, pHotcue);
    EXPECT_NEAR((2.0 + 0.09491) * 44100, pHotcue->getPosition().value(), 2);
    const mixxx::BeatsPointer pStemBeats = m_pStem->getBeats();
    ASSERT_NE(nullptr, pStemBeats);
    EXPECT_NEAR((1.0 + 0.09491) * 44100,
            pStemBeats->findClosestBeat(mixxx::audio::FramePos(44100)).value(),
            1);
}

// andy-custom (CP116): the per-row "Replace with Stem Version / Original"
// entry of the playlist track menu.
TEST_F(StemOriginalDbTest, playlistRowsAreReplacedInPlace) {
    const LibraryEntry originalA = addTrack(
            QStringLiteral("library"), QStringLiteral("Artist - A.mp3"));
    const LibraryEntry stemA = addTrack(
            QStringLiteral("stems"), QStringLiteral("Artist - A.stem.m4a"));
    // No stem file for B
    const LibraryEntry originalB = addTrack(
            QStringLiteral("library"), QStringLiteral("Artist - B.mp3"));
    const LibraryEntry originalC = addTrack(
            QStringLiteral("library"), QStringLiteral("Artist - C.mp3"));
    const LibraryEntry stemC = addTrack(
            QStringLiteral("stems"), QStringLiteral("Artist - C.stem.mp4"));
    const LibraryEntry originalD = addTrack(
            QStringLiteral("library"), QStringLiteral("Artist - D.mp3"));
    addTrack(QStringLiteral("stems"), QStringLiteral("Artist - D.stem.mp4"));

    PlaylistDAO& playlistDao = internalCollection()->getPlaylistDAO();
    const int playlistId = playlistDao.createPlaylist(QStringLiteral("Set"));
    ASSERT_NE(kInvalidPlaylistId, playlistId);
    ASSERT_TRUE(playlistDao.appendTracksToPlaylist(
            {originalA.trackId, originalB.trackId, stemC.trackId, originalD.trackId},
            playlistId));

    PlaylistTableModel model(nullptr, trackCollectionManager(), "mixxx.db.model.test");
    model.selectPlaylist(playlistId);
    model.select();
    ASSERT_EQ(4, model.rowCount());

    // Select A, B and C; D is not selected and must stay the original.
    QModelIndexList selection;
    for (int row = 0; row < model.rowCount(); ++row) {
        const QModelIndex index = model.index(row, 0);
        if (model.getTrackId(index) != originalD.trackId) {
            selection.append(index);
        }
    }
    ASSERT_EQ(3, selection.size());

    // A -> stem, B has no stem and stays, C (a stem) -> original
    EXPECT_EQ(2, model.replaceTracksWithCounterparts(selection));
    EXPECT_EQ((QList<TrackId>{
                      stemA.trackId, originalB.trackId, originalC.trackId, originalD.trackId}),
            playlistDao.getTrackIdsInPlaylistOrder(playlistId));
}

TEST_F(StemOriginalDbTest, lockedPlaylistRowsAreNotReplaced) {
    const LibraryEntry original = addTrack(
            QStringLiteral("library"), QStringLiteral("Artist - A.mp3"));
    addTrack(QStringLiteral("stems"), QStringLiteral("Artist - A.stem.m4a"));

    PlaylistDAO& playlistDao = internalCollection()->getPlaylistDAO();
    const int playlistId = playlistDao.createPlaylist(QStringLiteral("Locked"));
    ASSERT_TRUE(playlistDao.appendTracksToPlaylist({original.trackId}, playlistId));
    playlistDao.setPlaylistLocked(playlistId, true);

    PlaylistTableModel model(nullptr, trackCollectionManager(), "mixxx.db.model.test");
    model.selectPlaylist(playlistId);
    model.select();
    ASSERT_EQ(1, model.rowCount());

    EXPECT_EQ(0, model.replaceTracksWithCounterparts({model.index(0, 0)}));
    EXPECT_EQ(QList<TrackId>{original.trackId},
            playlistDao.getTrackIdsInPlaylistOrder(playlistId));
}

// Real files: set STEM_ALIGN_PAIRS to "original|stem;original|stem;..." to
// decode and measure actual pairs with Mixxx's own decoders.
TEST(StemAudioAlignTest, realFilePairsFromEnvironment) {
    const QString pairs = qEnvironmentVariable("STEM_ALIGN_PAIRS");
    if (pairs.isEmpty()) {
        GTEST_SKIP() << "STEM_ALIGN_PAIRS not set";
    }
    ASSERT_TRUE(SoundSourceProxy::registerProviders());
    const auto pairList = pairs.split(QChar(';'), Qt::SkipEmptyParts);
    for (const QString& pair : pairList) {
        const QStringList paths = pair.split(QChar('|'));
        ASSERT_EQ(2, paths.size());
        const auto offset = mixxx::stemaudioalign::measureTrackOffset(
                Track::newTemporary(paths[0]), Track::newTemporary(paths[1]));
        if (offset) {
            printf("REAL %+8.2f ms  corr=%.3f  %s\n",
                    offset->seconds * 1000.0,
                    offset->correlation,
                    qPrintable(paths[1]));
        } else {
            printf("REAL  none              %s\n", qPrintable(paths[1]));
        }
        fflush(stdout);
    }
}

// B2 (CP172): a stem track shows its original's cover art, Mixxx only.
// LibraryTest for the sound source providers (embedded cover extraction).
class StemCoverTest : public LibraryTest {
  protected:
    void SetUp() override {
        ASSERT_TRUE(m_tempDir.isValid());
        m_coverDir = QDir(m_tempDir.path()).filePath(QStringLiteral("andy_stem_covers"));
    }

    QTemporaryDir m_tempDir;
    QString m_coverDir;
};

TEST_F(StemCoverTest, noCoverOnOriginalLeavesStemAlone) {
    TrackPointer pOriginal = newTrack(kOriginalLocation, 44100);
    TrackPointer pStem = newTrack(kStemLocation, 44100);
    const CoverInfoRelative before = pStem->getCoverInfo();
    EXPECT_EQ(mixxx::stemoriginal::CoverCopyResult::NoCoverOnSource,
            mixxx::stemoriginal::copyCoverFromOriginal(*pStem, *pOriginal, m_coverDir));
    EXPECT_EQ(before, pStem->getCoverInfo());
    EXPECT_FALSE(QDir(m_coverDir).exists());
}

TEST_F(StemCoverTest, fileCoverIsSharedByAbsolutePath) {
    // Original next to its folder cover, referenced relatively like Mixxx's
    // cover guesser does.
    const QDir musicDir(m_tempDir.path());
    QImage image(32, 32, QImage::Format_RGB32);
    image.fill(QColor(200, 30, 40));
    ASSERT_TRUE(image.save(musicDir.filePath(QStringLiteral("folder.png"))));
    TrackPointer pOriginal = newTrack(
            musicDir.filePath(QStringLiteral("Artist - Title.mp3")), 44100);
    CoverInfoRelative originalInfo;
    originalInfo.source = CoverInfoRelative::GUESSED;
    originalInfo.type = CoverInfoRelative::FILE;
    originalInfo.coverLocation = QStringLiteral("folder.png");
    originalInfo.setImageDigest(QImage(musicDir.filePath(QStringLiteral("folder.png"))));
    pOriginal->setCoverInfo(originalInfo);

    // The stem lives in another directory, so the relative path would break.
    TrackPointer pStem = newTrack(kStemLocation, 44100);
    EXPECT_EQ(mixxx::stemoriginal::CoverCopyResult::Copied,
            mixxx::stemoriginal::copyCoverFromOriginal(*pStem, *pOriginal, m_coverDir));
    const CoverInfo stemInfo = pStem->getCoverInfoWithLocation();
    EXPECT_EQ(CoverInfoRelative::USER_SELECTED, stemInfo.source);
    EXPECT_EQ(CoverInfoRelative::FILE, stemInfo.type);
    EXPECT_EQ(QFileInfo(musicDir.filePath(QStringLiteral("folder.png"))).absoluteFilePath(),
            stemInfo.coverLocation);
    EXPECT_EQ(originalInfo.imageDigest(), stemInfo.imageDigest());
    EXPECT_EQ(originalInfo.color, stemInfo.color);
    // Nothing extracted for a file cover.
    EXPECT_FALSE(QDir(m_coverDir).exists());
    // And Mixxx can actually load it from the stem's point of view.
    const auto loaded = stemInfo.loadImage(TrackPointer());
    EXPECT_EQ(CoverInfo::LoadedImage::Result::Ok, loaded.result);

    // Second run: nothing to do.
    EXPECT_EQ(mixxx::stemoriginal::CoverCopyResult::Unchanged,
            mixxx::stemoriginal::copyCoverFromOriginal(*pStem, *pOriginal, m_coverDir));
}

TEST_F(StemCoverTest, embeddedCoverIsExtractedOnceAndNeverWrittenIntoFiles) {
    const QString originalPath = getTestDir().filePath(
            QStringLiteral("id3-test-data/cover-test-øé~ł€˚-jpg.mp3"));
    ASSERT_TRUE(QFileInfo::exists(originalPath));
    const QByteArray originalBytesBefore = [&] {
        QFile f(originalPath);
        EXPECT_TRUE(f.open(QIODevice::ReadOnly));
        return f.readAll();
    }();
    TrackPointer pOriginal = newTrack(originalPath, 44100);
    CoverInfoRelative originalInfo;
    originalInfo.source = CoverInfoRelative::GUESSED;
    originalInfo.type = CoverInfoRelative::METADATA;
    pOriginal->setCoverInfo(originalInfo);

    TrackPointer pStem = newTrack(kStemLocation, 44100);
    EXPECT_EQ(mixxx::stemoriginal::CoverCopyResult::Copied,
            mixxx::stemoriginal::copyCoverFromOriginal(*pStem, *pOriginal, m_coverDir));
    const CoverInfo stemInfo = pStem->getCoverInfoWithLocation();
    EXPECT_EQ(CoverInfoRelative::USER_SELECTED, stemInfo.source);
    EXPECT_EQ(CoverInfoRelative::FILE, stemInfo.type);
    EXPECT_TRUE(stemInfo.coverLocation.startsWith(m_coverDir));
    EXPECT_TRUE(stemInfo.coverLocation.endsWith(QStringLiteral(".jpg")));
    EXPECT_TRUE(stemInfo.hasCacheKey());
    const auto loaded = stemInfo.loadImage(TrackPointer());
    ASSERT_EQ(CoverInfo::LoadedImage::Result::Ok, loaded.result);
    // Cache key matches what is on disk.
    EXPECT_EQ(CoverImageUtils::calculateDigest(loaded.image), stemInfo.imageDigest());

    // A second stem of the same album art reuses the one file.
    TrackPointer pStem2 = newTrack(QStringLiteral("/music/stems/Other.stem.m4a"), 44100);
    EXPECT_EQ(mixxx::stemoriginal::CoverCopyResult::Copied,
            mixxx::stemoriginal::copyCoverFromOriginal(*pStem2, *pOriginal, m_coverDir));
    EXPECT_EQ(stemInfo.coverLocation, pStem2->getCoverInfo().coverLocation);
    EXPECT_EQ(1, QDir(m_coverDir).entryList(QDir::Files).size());

    // The original's audio file was not touched.
    QFile f(originalPath);
    ASSERT_TRUE(f.open(QIODevice::ReadOnly));
    EXPECT_EQ(originalBytesBefore, f.readAll());
}

// ---- B3 (Andy 2026-12-06): bank-1 hotcues shared between original and stem.

TEST_F(StemOriginalTest, hotcueSlotFollowsWithTheCodecDelayAndSampleRate) {
    TrackPointer pStem48 = newTrack(kStemLocation, 48000);
    const CuePointer pLoop = m_pOriginal->createAndAddCue(mixxx::CueType::Loop,
            2,
            mixxx::audio::FramePos(44100),  // 1.0 s
            mixxx::audio::FramePos(88200),  // 2.0 s
            mixxx::RgbColor(0x32BE44));
    pLoop->setLabel(QStringLiteral("sync"));

    // Stem audio 100 ms later.
    EXPECT_TRUE(mixxx::stemoriginal::copyHotcueSlotToCounterpart(*pStem48, *m_pOriginal, 2, 0.1));
    const CuePointer pCopy = pStem48->findHotcueByIndex(2);
    ASSERT_NE(nullptr, pCopy);
    EXPECT_EQ(mixxx::CueType::Loop, pCopy->getType());
    EXPECT_NEAR(1.1 * 48000, pCopy->getPosition().value(), 1);
    EXPECT_NEAR(2.1 * 48000, pCopy->getEndPosition().value(), 1);
    EXPECT_EQ(mixxx::RgbColor(0x32BE44), pCopy->getColor());
    EXPECT_EQ(QStringLiteral("sync"), pCopy->getLabel());

    // Nothing changed -> nothing to do; the banks agree once moved by the offset.
    EXPECT_FALSE(mixxx::stemoriginal::copyHotcueSlotToCounterpart(*pStem48, *m_pOriginal, 2, 0.1));
    const auto original = mixxx::stemoriginal::hotcueBankOf(*m_pOriginal);
    const auto stem = mixxx::stemoriginal::hotcueBankOf(*pStem48);
    EXPECT_TRUE(mixxx::stemoriginal::sameHotcue(original[2], stem[2], 0.1));
    EXPECT_FALSE(mixxx::stemoriginal::sameHotcue(original[2], stem[2], 0.0));

    // Moved on the original -> moved on the stem.
    pLoop->setStartAndEndPosition(mixxx::audio::FramePos(2 * 44100),
            mixxx::audio::FramePos(3 * 44100));
    EXPECT_TRUE(mixxx::stemoriginal::copyHotcueSlotToCounterpart(*pStem48, *m_pOriginal, 2, 0.1));
    EXPECT_NEAR(2.1 * 48000, pStem48->findHotcueByIndex(2)->getPosition().value(), 1);

    // Deleted on the original -> gone on the stem.
    m_pOriginal->removeCue(pLoop);
    EXPECT_TRUE(mixxx::stemoriginal::copyHotcueSlotToCounterpart(*pStem48, *m_pOriginal, 2, 0.1));
    EXPECT_EQ(nullptr, pStem48->findHotcueByIndex(2));
}

TEST_F(StemOriginalTest, moveHotcueSlotKeepsEverythingButTheSlot) {
    const CuePointer pCue = m_pOriginal->createAndAddCue(mixxx::CueType::HotCue,
            4, // pad 5
            mixxx::audio::FramePos(44100),
            mixxx::audio::FramePos(),
            mixxx::RgbColor(0xFF0000));
    pCue->setLabel(QStringLiteral("x"));
    m_pOriginal->createAndAddCue(mixxx::CueType::HotCue,
            9,
            mixxx::audio::FramePos(1000),
            mixxx::audio::FramePos());
    EXPECT_FALSE(mixxx::stemoriginal::moveHotcueSlot(*m_pOriginal, 4, 9)); // taken
    EXPECT_FALSE(mixxx::stemoriginal::moveHotcueSlot(*m_pOriginal, 5, 8)); // empty
    ASSERT_TRUE(mixxx::stemoriginal::moveHotcueSlot(*m_pOriginal, 4, 8));
    EXPECT_EQ(nullptr, m_pOriginal->findHotcueByIndex(4));
    const CuePointer pMoved = m_pOriginal->findHotcueByIndex(8);
    ASSERT_NE(nullptr, pMoved);
    EXPECT_DOUBLE_EQ(44100, pMoved->getPosition().value());
    EXPECT_EQ(mixxx::RgbColor(0xFF0000), pMoved->getColor());
    EXPECT_EQ(QStringLiteral("x"), pMoved->getLabel());
}

TEST_F(StemOriginalTest, bankTwoIsSharedHotcueSeventeenIsNot) {
    // N2 (Andy): hotcues 9-16 are shared too.
    m_pOriginal->createAndAddCue(mixxx::CueType::HotCue,
            8, // hotcue 9
            mixxx::audio::FramePos(44100),
            mixxx::audio::FramePos());
    EXPECT_TRUE(mixxx::stemoriginal::copyHotcueSlotToCounterpart(*m_pStem, *m_pOriginal, 8, 0.0));
    EXPECT_NE(nullptr, m_pStem->findHotcueByIndex(8));
    EXPECT_EQ(QList<int>{8},
            mixxx::stemoriginal::changedHotcueSlots(mixxx::stemoriginal::HotcueBank{},
                    mixxx::stemoriginal::hotcueBankOf(*m_pOriginal)));
    // Hotcue 17 and beyond stay per file.
    m_pOriginal->createAndAddCue(mixxx::CueType::HotCue,
            16,
            mixxx::audio::FramePos(88200),
            mixxx::audio::FramePos());
    EXPECT_FALSE(
            mixxx::stemoriginal::copyHotcueSlotToCounterpart(*m_pStem, *m_pOriginal, 16, 0.0));
    EXPECT_EQ(nullptr, m_pStem->findHotcueByIndex(16));
}

TEST_F(StemOriginalTest, aOneMarkerKeepsItsOwnColourOnEachFile) {
    const QString one = mixxx::bargrid::markedLabel(mixxx::bargrid::MarkerKind::One, QString());
    const CuePointer pOne = m_pOriginal->createAndAddCue(mixxx::CueType::HotCue,
            0,
            mixxx::audio::FramePos(44100),
            mixxx::audio::FramePos(),
            mixxx::RgbColor(0xC50A08)); // red = off the count on the original
    pOne->setLabel(one);
    const CuePointer pStemOne = m_pStem->createAndAddCue(mixxx::CueType::HotCue,
            0,
            mixxx::audio::FramePos(44100),
            mixxx::audio::FramePos(),
            mixxx::RgbColor(0x42D4F4)); // cyan on the stem's own grid
    pStemOne->setLabel(one);
    EXPECT_FALSE(mixxx::stemoriginal::copyHotcueSlotToCounterpart(*m_pStem, *m_pOriginal, 0, 0.0));
    EXPECT_EQ(mixxx::RgbColor(0x42D4F4), pStemOne->getColor());
    // A colour-only change of a ONE (the automatic recolour) is not an edit.
    const auto before = mixxx::stemoriginal::hotcueBankOf(*m_pOriginal);
    pOne->setColor(mixxx::RgbColor(0x42D4F4));
    EXPECT_TRUE(mixxx::stemoriginal::changedHotcueSlots(
            before, mixxx::stemoriginal::hotcueBankOf(*m_pOriginal))
                        .isEmpty());
    // A plain cue's colour is.
    const CuePointer pPlain = m_pOriginal->createAndAddCue(mixxx::CueType::HotCue,
            1,
            mixxx::audio::FramePos(88200),
            mixxx::audio::FramePos(),
            mixxx::RgbColor(0xFF8000));
    const auto withPlain = mixxx::stemoriginal::hotcueBankOf(*m_pOriginal);
    pPlain->setColor(mixxx::RgbColor(0xF8D200));
    EXPECT_EQ(QList<int>{1},
            mixxx::stemoriginal::changedHotcueSlots(
                    withPlain, mixxx::stemoriginal::hotcueBankOf(*m_pOriginal)));
}
