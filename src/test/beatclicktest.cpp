#include "engine/beatclick.h"

#include <gtest/gtest.h>

#include <cmath>
#include <vector>

#include "engine/effects/groupfeaturestate.h"
#include "engine/engine.h"
#include "util/types.h"

namespace {

constexpr std::size_t kFramesPerBuffer = 1024;
constexpr std::size_t kBufferSize = kFramesPerBuffer * mixxx::kEngineChannelOutputCount;
const auto kSampleRate = mixxx::audio::SampleRate(44100);
// 120 BPM
constexpr double kBeatSeconds = 0.5;

GroupFeatureState beatState(double fractionAtBufferEnd, double scratchRate = 1.0) {
    GroupFeatureState features;
    features.beat_length = GroupFeatureBeatLength{kBeatSeconds, scratchRate};
    features.beat_fraction_buffer_end = fractionAtBufferEnd;
    return features;
}

/// Index of the first frame that is not silent, or -1 if the buffer is silent.
int firstLoudFrame(const std::vector<CSAMPLE>& buffer) {
    for (std::size_t i = 0; i < buffer.size(); i += mixxx::kEngineChannelOutputCount) {
        if (buffer[i] != 0.0f) {
            return static_cast<int>(i / mixxx::kEngineChannelOutputCount);
        }
    }
    return -1;
}

class BeatClickTest : public testing::Test {
  protected:
    void process(const GroupFeatureState& features, bool withSecondary = false) {
        m_buffer.assign(kBufferSize, 0.0f);
        m_secondary.assign(kBufferSize, 0.0f);
        m_beatClick.process(m_buffer.data(),
                withSecondary ? m_secondary.data() : nullptr,
                kBufferSize,
                kSampleRate,
                features,
                1.0f);
    }

    BeatClick m_beatClick;
    std::vector<CSAMPLE> m_buffer;
    std::vector<CSAMPLE> m_secondary;
};

TEST_F(BeatClickTest, ClicksOnTheBeatThatFellIntoThisBuffer) {
    // The beat is 22 frames (0.001 * 0.5 s * 44100) before the end of the buffer.
    process(beatState(0.001));
    EXPECT_EQ(static_cast<int>(kFramesPerBuffer) - 22, firstLoudFrame(m_buffer));
}

TEST_F(BeatClickTest, StaysSilentWhenNoBeatIsInThisBuffer) {
    // Half a beat back is far outside a 1024 frame buffer.
    process(beatState(0.5));
    EXPECT_EQ(-1, firstLoudFrame(m_buffer));
}

TEST_F(BeatClickTest, StaysSilentWhileStopped) {
    process(beatState(0.001, /*scratchRate*/ 0.0));
    EXPECT_EQ(-1, firstLoudFrame(m_buffer));
}

TEST_F(BeatClickTest, StaysSilentWithoutBeatgrid) {
    process(GroupFeatureState{});
    EXPECT_EQ(-1, firstLoudFrame(m_buffer));
}

TEST_F(BeatClickTest, ContinuesAClickAcrossBufferBoundaries) {
    process(beatState(0.001));
    ASSERT_NE(-1, firstLoudFrame(m_buffer));
    // No beat in the next buffer, but the click is only 22 frames in.
    process(beatState(0.5));
    EXPECT_EQ(0, firstLoudFrame(m_buffer));
}

TEST_F(BeatClickTest, ResetDropsTheClickInFlight) {
    process(beatState(0.001));
    m_beatClick.reset();
    process(beatState(0.5));
    EXPECT_EQ(-1, firstLoudFrame(m_buffer));
}

TEST_F(BeatClickTest, FeedsTheSecondaryBufferIdentically) {
    process(beatState(0.001), /*withSecondary*/ true);
    EXPECT_EQ(m_buffer, m_secondary);
    EXPECT_NE(-1, firstLoudFrame(m_secondary));
}

TEST_F(BeatClickTest, ClicksAtEveryGainWithoutTouchingTheRestOfTheBuffer) {
    m_buffer.assign(kBufferSize, 0.0f);
    m_beatClick.process(m_buffer.data(),
            nullptr,
            kBufferSize,
            kSampleRate,
            beatState(0.001),
            0.5f);
    const int loud = firstLoudFrame(m_buffer);
    ASSERT_NE(-1, loud);
    // Everything before the beat is untouched.
    for (int i = 0; i < loud * static_cast<int>(mixxx::kEngineChannelOutputCount); ++i) {
        ASSERT_EQ(0.0f, m_buffer[i]) << "sample " << i;
    }
}

// andy-custom (Andy voice 2026-12-08 18:59, sample v3): accents on the ONEs.

TEST(BeatClickAccentTest, PicksPhraseThenBarThenBeat) {
    const std::vector<double> bars{1000.0, 5000.0};
    const std::vector<double> phrases{9000.0};
    EXPECT_EQ(BeatClick::Accent::Phrase, BeatClick::accentAt(bars, phrases, 9000.5));
    EXPECT_EQ(BeatClick::Accent::Bar, BeatClick::accentAt(bars, phrases, 4999.0));
    EXPECT_EQ(BeatClick::Accent::Beat, BeatClick::accentAt(bars, phrases, 3000.0));
    EXPECT_EQ(BeatClick::Accent::Beat, BeatClick::accentAt(bars, phrases, 1010.0));
    EXPECT_EQ(BeatClick::Accent::Beat, BeatClick::accentAt(bars, phrases, std::nan("")));
    EXPECT_EQ(BeatClick::Accent::Beat, BeatClick::accentAt({}, {}, 1000.0));
}

std::vector<CSAMPLE> clickBuffer(BeatClick* pClick, double prevBeatFrame, double scratchRate = 1.0) {
    // Backwards the beat just crossed is the next one: the fraction sits near 1.
    const double fraction = scratchRate < 0 ? 0.999 : 0.001;
    std::vector<CSAMPLE> buffer(kBufferSize, 0.0f);
    pClick->process(buffer.data(),
            nullptr,
            kBufferSize,
            kSampleRate,
            beatState(fraction, scratchRate),
            1.0f,
            prevBeatFrame,
            prevBeatFrame + 22050.0);
    return buffer;
}

TEST(BeatClickAccentTest, BarAndPhraseOnesSoundDifferentFromPlainBeats) {
    BeatClick plain;
    const std::vector<CSAMPLE> beat = clickBuffer(&plain, 1000.0);

    BeatClick accented;
    accented.setOnes({1000.0}, {50000.0});
    const std::vector<CSAMPLE> bar = clickBuffer(&accented, 1000.0);
    EXPECT_EQ(firstLoudFrame(beat), firstLoudFrame(bar)); // same timing
    EXPECT_NE(beat, bar);

    BeatClick phrased;
    phrased.setOnes({1000.0}, {50000.0});
    const std::vector<CSAMPLE> phrase = clickBuffer(&phrased, 50000.0);
    EXPECT_EQ(firstLoudFrame(beat), firstLoudFrame(phrase));
    EXPECT_NE(beat, phrase);
    EXPECT_NE(bar, phrase);

    // a beat that is no ONE keeps the plain click
    BeatClick other;
    other.setOnes({1000.0}, {50000.0});
    EXPECT_EQ(beat, clickBuffer(&other, 30000.0));
}

TEST(BeatClickAccentTest, BackwardsUsesTheNextBeat) {
    BeatClick plain;
    const std::vector<CSAMPLE> beat = clickBuffer(&plain, 1000.0, -1.0);
    ASSERT_NE(-1, firstLoudFrame(beat));
    BeatClick accented;
    accented.setOnes({1000.0 + 22050.0}, {}); // the NEXT beat is the bar ONE
    EXPECT_NE(beat, clickBuffer(&accented, 1000.0, -1.0));
    BeatClick wrongSide;
    wrongSide.setOnes({1000.0}, {}); // the previous beat is not the one crossed
    EXPECT_EQ(beat, clickBuffer(&wrongSide, 1000.0, -1.0));
}

TEST(BeatClickAccentTest, PhrasePipRingsOnIntoTheNextBuffers) {
    BeatClick phrased;
    phrased.setOnes({}, {1000.0});
    clickBuffer(&phrased, 1000.0);
    // The recorded click is ~1000 frames; the pip lasts 0.12 s (5292 frames),
    // so the fourth buffer after the beat still carries it.
    std::vector<CSAMPLE> later;
    for (int i = 0; i < 4; ++i) {
        later.assign(kBufferSize, 0.0f);
        phrased.process(later.data(), nullptr, kBufferSize, kSampleRate, beatState(0.5), 1.0f);
    }
    EXPECT_NE(-1, firstLoudFrame(later));

    BeatClick plain;
    clickBuffer(&plain, 1000.0);
    for (int i = 0; i < 4; ++i) {
        later.assign(kBufferSize, 0.0f);
        plain.process(later.data(), nullptr, kBufferSize, kSampleRate, beatState(0.5), 1.0f);
    }
    EXPECT_EQ(-1, firstLoudFrame(later));
}

} // namespace
