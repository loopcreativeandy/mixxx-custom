#pragma once

#include <QColor>
#include <algorithm>
#include <cmath>

#include "track/bargrid.h"
#include "track/beats.h"
#include "waveform/renderers/waveformwidgetrenderer.h"

// Zoomed far out, beat lines crowd into a solid comb. Once they sit closer
// than kMinBeatSpacingPx we only draw the bars, and once the bars sit closer
// than kMinBarSpacingPx no lines at all (andy-custom, Andy 2026-12-05 note
// 1205-233729: "zoomed out only ONEs, further out no lines").
//
// andy-custom (IDEA-29): with a bar grid (ONEs) the kept lines are the real
// bars (every ONE), and every ONE is drawn as a bar line (white, same width as
// a beat line, the other beat lines greyer) at any zoom. Without bars (Not 4/4,
// no beats data) every 4th beat is kept, counted from the grid's first marker,
// so they don't hop around while scrolling.
namespace beatgridthinning {

/// Every beat while beats are at least this many (logical) pixels apart.
constexpr double kMinBeatSpacingPx = 16.0;
/// Then only bars while bars are at least this far apart; closer = no lines.
constexpr double kMinBarSpacingPx = 20.0;
/// Skin <BarColor> / <BarIrregularColor> defaults (andy-custom IDEA-29).
inline const QColor kDefaultBarColor = QColor(0xFF, 0xFF, 0xFF);          // white
inline const QColor kDefaultBarIrregularColor = QColor(0xFF, 0x9F, 0x43); // orange: ONEs jump

/// Beat lines of a track WITH ONEs: the skin beat colour half-way to mid-grey,
/// so the white ONE lines stand out (Andy 1205-135459: "others greyer").
inline QColor greyedBeatColor(const QColor& beatColor) {
    constexpr int kGrey = 0x80;
    return QColor((beatColor.red() + kGrey) / 2,
            (beatColor.green() + kGrey) / 2,
            (beatColor.blue() + kGrey) / 2);
}
/// Opacity (0..1) of greyed beat lines, from the beat grid opacity preference.
inline float greyedBeatAlpha(float alpha) {
    return alpha * 0.7f;
}
/// Opacity (0..1) of ONE lines: brighter than the beats (0.5 → 0.71, 1 → 1).
inline float barAlpha(float alpha) {
    return std::sqrt(std::max(0.f, alpha));
}

enum class Line {
    Skip,
    Beat,
    One,
};

struct Plan {
    int stride = 1;           // 0 = draw nothing
    long long firstIndex = 0; // beat index (from the first marker) of the first beat in range
    const mixxx::bargrid::BarCounter* pBars = nullptr; // nullptr = no ONEs

    Line line(long long index) const {
        if (stride == 0) {
            return Line::Skip;
        }
        if (pBars) {
            const mixxx::bargrid::BarCounter::Pos pos = pBars->at(index);
            if (pos.isOne()) {
                return Line::One;
            }
            return stride == 1 ? Line::Beat : Line::Skip;
        }
        if (stride <= 1) {
            return Line::Beat;
        }
        return ((index % stride) + stride) % stride == 0 ? Line::Beat : Line::Skip;
    }
    bool keep(long long index) const {
        return line(index) != Line::Skip;
    }
};

/// 1 = every beat, 4 = bars only, 0 = nothing (beats `pxPerBeat` pixels apart).
inline int strideFor(double pxPerBeat) {
    if (pxPerBeat >= kMinBeatSpacingPx) {
        return 1;
    }
    if (pxPerBeat * mixxx::bargrid::kBeatsPerBar >= kMinBarSpacingPx) {
        return 4;
    }
    return 0;
}

/// pBars: the track's bar counter (empty counter or nullptr = no ONEs).
inline Plan plan(const mixxx::BeatsPointer& pBeats,
        WaveformWidgetRenderer* pRenderer,
        mixxx::audio::FramePos startPosition,
        ::WaveformRendererAbstract::PositionSource positionType =
                ::WaveformRendererAbstract::Play,
        const mixxx::bargrid::BarCounter* pBars = nullptr) {
    Plan result;
    if (pBars && !pBars->isEmpty()) {
        result.pBars = pBars;
    }
    auto it = pBeats->iteratorFrom(startPosition);
    if (it == pBeats->cend()) {
        return result;
    }
    const mixxx::audio::FramePos first = *it;
    // Exact beat index (iterator distance, right for beat maps too) - the bar
    // counter counts in the same indices.
    result.firstIndex = static_cast<long long>(it - pBeats->cfirstmarker());
    ++it;
    if (it == pBeats->cend()) {
        return result;
    }
    const mixxx::audio::FramePos second = *it;
    const double beatFrames = second - first;
    if (!(beatFrames > 0.0)) {
        return result;
    }
    const double pxPerBeat = std::abs(
            pRenderer->transformSamplePositionInRendererWorld(
                    second.toEngineSamplePos(), positionType) -
            pRenderer->transformSamplePositionInRendererWorld(
                    first.toEngineSamplePos(), positionType));
    result.stride = strideFor(pxPerBeat);
    return result;
}

} // namespace beatgridthinning
