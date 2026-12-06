#pragma once

#include <algorithm>
#include <cmath>

#include "util/fpclassify.h"

// Andy's custom build (F1): show the deck filter (quick effect super knob)
// live in the scrolling waveforms, the same way the EQ knobs already show.
//
// Approximation of Mixxx's built-in Filter effect as the quick effect:
// super1 = 0.5 is neutral, towards 0 a lowpass sweeps down, towards 1 a
// highpass sweeps up. Both corners move on a log scale between kMinCorner and
// kMaxCorner (see effects/backends/builtin/filtereffect.cpp). Each waveform
// band (low < 600 Hz, mid 600-4000 Hz, high > 4000 Hz, see
// analyzer/analyzerwaveform.cpp) gets the log-scale fraction of the band that
// still passes the cutoff as its visual gain.
namespace mixxx {
namespace quickfilter {

constexpr double kMinCorner = 13.0;      // Hz
constexpr double kMaxCorner = 22050.0;   // Hz
constexpr double kLowMidFreqHz = 600.0;  // Hz
constexpr double kMidHighFreqHz = 4000.0; // Hz
// Tiny offsets around the knob centre (controller jitter, soft takeover) don't
// paint a ghost onto the waveform.
constexpr double kNeutralDeadzone = 0.02;

struct BandGains {
    float low = 1.0f;
    float mid = 1.0f;
    float high = 1.0f;
};

// Cutoff frequency for the filter amount in [0, 1] (0 = open, 1 = closed).
inline double cutoffHz(double amount, bool highpass) {
    const double logMin = std::log10(kMinCorner);
    const double logMax = std::log10(kMaxCorner);
    amount = std::clamp(amount, 0.0, 1.0);
    const double logFc = highpass
            ? logMin + amount * (logMax - logMin)
            : logMax - amount * (logMax - logMin);
    return std::pow(10.0, logFc);
}

// Fraction (log scale) of the band [loHz, hiHz] that passes the filter.
inline float passFraction(double loHz, double hiHz, double fcHz, bool highpass) {
    const double lo = std::log10(loHz);
    const double hi = std::log10(hiHz);
    const double fc = std::log10(fcHz);
    const double fraction = highpass ? (hi - fc) / (hi - lo) : (fc - lo) / (hi - lo);
    return static_cast<float>(std::clamp(fraction, 0.0, 1.0));
}

// Visual band gains for the quick effect super knob value (0..1, 0.5 neutral).
inline BandGains bandGainsForSuper(double super1) {
    BandGains gains;
    // Mixxx builds with -ffast-math: std::isfinite is folded away, so use
    // util_isfinite (built without fast-math) plus a positive range test.
    if (!util_isfinite(super1) || !(super1 >= 0.0 && super1 <= 1.0)) {
        return gains;
    }
    const double offset = super1 - 0.5;
    const double amount = std::abs(offset) * 2.0;
    if (amount < kNeutralDeadzone) {
        return gains;
    }
    const bool highpass = offset > 0;
    const double fc = cutoffHz(amount, highpass);
    gains.low = passFraction(kMinCorner, kLowMidFreqHz, fc, highpass);
    gains.mid = passFraction(kLowMidFreqHz, kMidHighFreqHz, fc, highpass);
    gains.high = passFraction(kMidHighFreqHz, kMaxCorner, fc, highpass);
    return gains;
}

} // namespace quickfilter
} // namespace mixxx
