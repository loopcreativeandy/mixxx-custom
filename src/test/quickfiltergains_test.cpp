#include <gtest/gtest.h>

#include <bit>
#include <cstdint>

#include "waveform/renderers/quickfiltergains.h"

using namespace mixxx::quickfilter;

namespace {

TEST(QuickFilterGainsTest, NeutralKnobLeavesAllBands) {
    for (double super1 : {0.5, 0.495, 0.505}) {
        const BandGains g = bandGainsForSuper(super1);
        EXPECT_FLOAT_EQ(1.0f, g.low);
        EXPECT_FLOAT_EQ(1.0f, g.mid);
        EXPECT_FLOAT_EQ(1.0f, g.high);
    }
}

TEST(QuickFilterGainsTest, HighpassCutsLowsFirst) {
    // Corner at ~120 Hz: part of the lows gone, mids/highs untouched.
    const BandGains g = bandGainsForSuper(0.65);
    EXPECT_LT(g.low, 1.0f);
    EXPECT_GT(g.low, 0.0f);
    EXPECT_FLOAT_EQ(1.0f, g.mid);
    EXPECT_FLOAT_EQ(1.0f, g.high);
}

TEST(QuickFilterGainsTest, LowpassCutsHighsFirst) {
    // Corner at ~6.7 kHz: part of the highs gone, lows/mids untouched.
    const BandGains g = bandGainsForSuper(0.42);
    EXPECT_FLOAT_EQ(1.0f, g.low);
    EXPECT_FLOAT_EQ(1.0f, g.mid);
    EXPECT_LT(g.high, 1.0f);
    EXPECT_GT(g.high, 0.0f);
}

TEST(QuickFilterGainsTest, FullyClosed) {
    const BandGains hp = bandGainsForSuper(1.0);
    EXPECT_NEAR(0.0f, hp.low, 1e-6);
    EXPECT_NEAR(0.0f, hp.mid, 1e-6);
    EXPECT_NEAR(0.0f, hp.high, 1e-6);
    const BandGains lp = bandGainsForSuper(0.0);
    EXPECT_NEAR(0.0f, lp.low, 1e-6);
    EXPECT_NEAR(0.0f, lp.mid, 1e-6);
    EXPECT_NEAR(0.0f, lp.high, 1e-6);
}

TEST(QuickFilterGainsTest, MonotonicSweep) {
    BandGains prev = bandGainsForSuper(0.5);
    for (int i = 51; i <= 100; ++i) {
        const BandGains g = bandGainsForSuper(i / 100.0);
        EXPECT_LE(g.low, prev.low);
        EXPECT_LE(g.mid, prev.mid);
        EXPECT_LE(g.high, prev.high);
        prev = g;
    }
    prev = bandGainsForSuper(0.5);
    for (int i = 49; i >= 0; --i) {
        const BandGains g = bandGainsForSuper(i / 100.0);
        EXPECT_LE(g.low, prev.low);
        EXPECT_LE(g.mid, prev.mid);
        EXPECT_LE(g.high, prev.high);
        prev = g;
    }
}

TEST(QuickFilterGainsTest, CutoffMatchesFilterEffectRange) {
    EXPECT_NEAR(kMaxCorner, cutoffHz(0.0, false), 1e-6);
    EXPECT_NEAR(kMinCorner, cutoffHz(1.0, false), 1e-6);
    EXPECT_NEAR(kMinCorner, cutoffHz(0.0, true), 1e-6);
    EXPECT_NEAR(kMaxCorner, cutoffHz(1.0, true), 1e-3);
}

TEST(QuickFilterGainsTest, NanAndOutOfRangeAreNeutral) {
    const double kNaN = std::bit_cast<double>(std::uint64_t{0x7FF8000000000000});
    const double kInf = std::bit_cast<double>(std::uint64_t{0x7FF0000000000000});
    for (double super1 : {kNaN, kInf, -kInf, 1.5, -0.5}) {
        const BandGains g = bandGainsForSuper(super1);
        EXPECT_FLOAT_EQ(1.0f, g.low);
        EXPECT_FLOAT_EQ(1.0f, g.mid);
        EXPECT_FLOAT_EQ(1.0f, g.high);
    }
}

} // namespace
