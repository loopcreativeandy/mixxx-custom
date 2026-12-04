// andy-custom CP159: [Controls],quantize_phase_sync_only.
// With quantize on, an UNSYNCED deck never snaps to another deck's beat:
// play starts exactly where it is, a quantized seek keeps the deck's own beat
// phase. A synced deck (or the setting off) behaves like stock Mixxx.

#include <gtest/gtest.h>

#include <cmath>

#include "control/controlobject.h"
#include "engine/sync/syncable.h"
#include "test/mockedenginebackendtest.h"
#include "track/beats.h"

namespace {

const ConfigKey kSettingKey(QStringLiteral("[Controls]"),
        QStringLiteral("quantize_phase_sync_only"));

// Beat distances are compared with this tolerance; the decks under test are
// at least ~0.3 beats apart, so it cleanly separates "matched" from "not".
constexpr double kPhaseEpsilon = 0.01;

// Circular distance of two beat fractions (0..1).
double phaseDiff(double a, double b) {
    double d = std::fabs(a - b);
    d = std::fmod(d, 1.0);
    return std::min(d, 1.0 - d);
}

class QuantizePhaseSyncOnlyTest : public MockedEngineBackendTest {
  protected:
    void SetUp() override {
        MockedEngineBackendTest::SetUp();
        const auto bpm = mixxx::Bpm(120);
        m_pTrack1->trySetBeats(mixxx::Beats::fromConstTempo(
                m_pTrack1->getSampleRate(), mixxx::audio::kStartFramePos, bpm));
        m_pTrack2->trySetBeats(mixxx::Beats::fromConstTempo(
                m_pTrack2->getSampleRate(), mixxx::audio::kStartFramePos, bpm));
        ControlObject::set(ConfigKey(m_sGroup1, "quantize"), 1.0);
        ControlObject::set(ConfigKey(m_sGroup2, "quantize"), 1.0);
        ProcessBuffer();
    }

    void setSetting(bool on) {
        ControlObject::set(kSettingKey, on ? 1.0 : 0.0);
    }

    double beatDistance(const QString& group) {
        return ControlObject::get(ConfigKey(group, "beat_distance"));
    }

    // Deck 1 plays until it sits roughly mid-beat, so it is clearly out of
    // phase with deck 2, which waits on the first beat (start of the track).
    void playDeck1ToMidBeat() {
        ControlObject::set(ConfigKey(m_sGroup1, "play"), 1.0);
        for (int i = 0; i < 400; ++i) {
            ProcessBuffer();
            const double bd = beatDistance(m_sGroup1);
            if (bd > 0.4 && bd < 0.6) {
                return;
            }
        }
        FAIL() << "deck 1 never reached mid-beat";
    }

    // Frames one buffer of normal playback moves a deck forward.
    double framesPerBuffer() {
        const auto before = m_pChannel1->getEngineBuffer()->getExactPlayPos();
        ProcessBuffer();
        return m_pChannel1->getEngineBuffer()->getExactPlayPos() - before;
    }
};

TEST_F(QuantizePhaseSyncOnlyTest, DefaultIsOn) {
    // The fixture switches it off for the stock engine tests; a fresh
    // control's default lives in EngineMixer.
    ControlObject* pSetting = ControlObject::getControl(kSettingKey);
    ASSERT_TRUE(pSetting);
    EXPECT_DOUBLE_EQ(1.0, pSetting->defaultValue());
}

TEST_F(QuantizePhaseSyncOnlyTest, UnsyncedPlayStartsWhereItIs) {
    setSetting(true);
    playDeck1ToMidBeat();
    const double oneBuffer = framesPerBuffer();
    ASSERT_GT(oneBuffer, 0.0);

    EXPECT_DOUBLE_EQ(0.0, m_pChannel2->getEngineBuffer()->getExactPlayPos().value());
    ControlObject::set(ConfigKey(m_sGroup2, "play"), 1.0);
    ProcessBuffer();

    // Played exactly one buffer from the start: nothing skipped.
    const double pos2 = m_pChannel2->getEngineBuffer()->getExactPlayPos().value();
    EXPECT_GT(pos2, 0.0);
    EXPECT_LE(pos2, oneBuffer * 1.01);
    EXPECT_GT(phaseDiff(beatDistance(m_sGroup1), beatDistance(m_sGroup2)), 0.2);
}

TEST_F(QuantizePhaseSyncOnlyTest, SettingOffPhaseMatchesLikeStock) {
    setSetting(false);
    playDeck1ToMidBeat();

    ControlObject::set(ConfigKey(m_sGroup2, "play"), 1.0);
    ProcessBuffer();

    EXPECT_LT(phaseDiff(beatDistance(m_sGroup1), beatDistance(m_sGroup2)),
            kPhaseEpsilon);
}

TEST_F(QuantizePhaseSyncOnlyTest, SyncedDeckStillPhaseMatches) {
    setSetting(true);
    ControlObject::set(ConfigKey(m_sGroup1, "sync_enabled"), 1.0);
    ControlObject::set(ConfigKey(m_sGroup2, "sync_enabled"), 1.0);
    playDeck1ToMidBeat();

    ControlObject::set(ConfigKey(m_sGroup2, "play"), 1.0);
    ProcessBuffer();

    EXPECT_LT(phaseDiff(beatDistance(m_sGroup1), beatDistance(m_sGroup2)),
            kPhaseEpsilon);
}

TEST_F(QuantizePhaseSyncOnlyTest, UnsyncedDeckIgnoresSyncedOtherDeck) {
    // Andy: it is about THIS deck's sync - a synced deck 1 changes nothing.
    setSetting(true);
    ControlObject::set(ConfigKey(m_sGroup1, "sync_enabled"), 1.0);
    playDeck1ToMidBeat();
    const double oneBuffer = framesPerBuffer();

    ControlObject::set(ConfigKey(m_sGroup2, "play"), 1.0);
    ProcessBuffer();

    const double pos2 = m_pChannel2->getEngineBuffer()->getExactPlayPos().value();
    EXPECT_GT(pos2, 0.0);
    EXPECT_LE(pos2, oneBuffer * 1.01);
}

TEST_F(QuantizePhaseSyncOnlyTest, UnsyncedQuantizedSeekKeepsOwnPhase) {
    setSetting(true);
    playDeck1ToMidBeat();
    ControlObject::set(ConfigKey(m_sGroup2, "play"), 1.0);
    ProcessBuffer();
    ProcessBuffer();
    const double ownPhaseBefore = beatDistance(m_sGroup2);
    // Phase advance of one buffer, measured on deck 2 itself.
    ProcessBuffer();
    const double step = beatDistance(m_sGroup2) - ownPhaseBefore;
    ASSERT_GT(step, 0.0);
    const double ownPhase = beatDistance(m_sGroup2);

    // Quantized seek (like a hotcue / beatjump) somewhere into the track.
    ControlObject::set(ConfigKey(m_sGroup2, "playposition"), 0.2);
    ProcessBuffer();

    EXPECT_LT(phaseDiff(ownPhase + step, beatDistance(m_sGroup2)), kPhaseEpsilon);
    EXPECT_GT(phaseDiff(beatDistance(m_sGroup1), beatDistance(m_sGroup2)), 0.2);
}

TEST_F(QuantizePhaseSyncOnlyTest, SettingOffQuantizedSeekTakesOtherPhase) {
    setSetting(false);
    // Deck 2 plays first until mid-beat; deck 1 then starts on beat 0 with
    // quantize off (no snap), so the two are clearly out of phase.
    ControlObject::set(ConfigKey(m_sGroup2, "play"), 1.0);
    bool midBeat = false;
    for (int i = 0; i < 400 && !midBeat; ++i) {
        ProcessBuffer();
        const double bd = beatDistance(m_sGroup2);
        midBeat = bd > 0.4 && bd < 0.6;
    }
    ASSERT_TRUE(midBeat);
    ControlObject::set(ConfigKey(m_sGroup1, "quantize"), 0.0);
    ControlObject::set(ConfigKey(m_sGroup1, "play"), 1.0);
    ProcessBuffer();
    ASSERT_GT(phaseDiff(beatDistance(m_sGroup1), beatDistance(m_sGroup2)), 0.2);

    // Stock: deck 2's quantized seek lines up with playing deck 1.
    ControlObject::set(ConfigKey(m_sGroup2, "playposition"), 0.2);
    ProcessBuffer();

    EXPECT_LT(phaseDiff(beatDistance(m_sGroup1), beatDistance(m_sGroup2)),
            kPhaseEpsilon);
}

} // namespace
