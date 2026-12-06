#include <gtest/gtest.h>

#include <bit>
#include <cstdint>

#include "control/controlobject.h"
#include "test/mixxxtest.h"
#include "waveform/renderers/quickfiltergains.h"
#include "waveform/renderers/waveformrenderersignalbase.h"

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

// F1 fix (Andy 2026-12-06): only the built-in Filter is drawn. Any other
// quick effect (Balance, ...) must leave the waveform unchanged, for the
// deck and for every stem group alike.
class QuickFilterControlsTest : public MixxxTest {
  protected:
    void SetUp() override {
        const QString group = QStringLiteral("[Channel1_Stem2]");
        const QString chain = QStringLiteral("[QuickEffectRack1_%1]").arg(group);
        const QString effect = QStringLiteral("[QuickEffectRack1_%1_Effect1]").arg(group);
        m_pSuper = std::make_unique<ControlObject>(ConfigKey(chain, "super1"));
        m_pChainEnabled = std::make_unique<ControlObject>(ConfigKey(chain, "enabled"));
        m_pEffectEnabled = std::make_unique<ControlObject>(ConfigKey(effect, "enabled"));
        m_pFilterLoaded = std::make_unique<ControlObject>(
                ConfigKey(effect, "andy_filter_loaded"));
        m_pChainEnabled->set(1.0);
        m_pEffectEnabled->set(1.0);
        m_pSuper->set(0.9); // highpass well past the dead zone
        m_pControls = std::make_unique<QuickFilterControls>(group);
    }

    std::unique_ptr<ControlObject> m_pSuper;
    std::unique_ptr<ControlObject> m_pChainEnabled;
    std::unique_ptr<ControlObject> m_pEffectEnabled;
    std::unique_ptr<ControlObject> m_pFilterLoaded;
    std::unique_ptr<QuickFilterControls> m_pControls;
};

TEST_F(QuickFilterControlsTest, FilterLoadedChangesWaveform) {
    m_pFilterLoaded->set(1.0);
    const BandGains g = m_pControls->gains();
    EXPECT_LT(g.low, 1.0f);
}

TEST_F(QuickFilterControlsTest, OtherEffectLeavesWaveform) {
    m_pFilterLoaded->set(0.0); // e.g. Balance loaded as quick effect
    for (double super1 : {0.0, 0.1, 0.9, 1.0}) {
        m_pSuper->set(super1);
        const BandGains g = m_pControls->gains();
        EXPECT_FLOAT_EQ(1.0f, g.low);
        EXPECT_FLOAT_EQ(1.0f, g.mid);
        EXPECT_FLOAT_EQ(1.0f, g.high);
    }
}

TEST_F(QuickFilterControlsTest, MissingFilterFlagLeavesWaveform) {
    // Group whose effect slot has no flag control -> neutral.
    m_pFilterLoaded.reset();
    QuickFilterControls controls(QStringLiteral("[Channel1_Stem2]"));
    const BandGains g = controls.gains();
    EXPECT_FLOAT_EQ(1.0f, g.low);
    EXPECT_FLOAT_EQ(1.0f, g.mid);
    EXPECT_FLOAT_EQ(1.0f, g.high);
}

} // namespace
