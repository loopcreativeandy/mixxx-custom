#pragma once

#include <QColor>
#include <cmath>

#include "track/bargrid.h"
#include "track/beats.h"
#include "waveform/renderers/waveformwidgetrenderer.h"

// Zoomed far out, beat lines crowd into a solid comb. Once they sit closer
// than kMinSpacingPx we only draw every 4th beat (bars), then every 16th
// (phrases), and past that no lines at all.
//
// andy-custom (IDEA-29): with a bar grid (ONEs) the kept lines are the real
// bars - every ONE at "bars", every 4th bar counted from its ONE at "phrases" -
// and every ONE is drawn as a bar line (thicker, own colour) at any zoom.
// Without bars (Not 4/4, no beats data) the kept beats are counted from the
// grid's first marker as before, so they don't hop around while scrolling.
namespace beatgridthinning {

constexpr double kMinSpacingPx = 6.0;
/// ONE lines are this many (logical) pixels wide, beat lines 1.
constexpr float kBarLineWidth = 3.f;
/// Skin <BarColor> / <BarIrregularColor> defaults (andy-custom IDEA-29).
inline const QColor kDefaultBarColor = QColor(0xFF, 0xE9, 0xA8);          // warm white
inline const QColor kDefaultBarIrregularColor = QColor(0xFF, 0x9F, 0x43); // orange: ONEs jump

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
                if (stride == 16 && ((pos.bar % 4) + 4) % 4 != 0) {
                    return Line::Skip;
                }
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
    if (pxPerBeat >= kMinSpacingPx) {
        return result;
    }
    if (pxPerBeat * 4 >= kMinSpacingPx) {
        result.stride = 4;
    } else if (pxPerBeat * 16 >= kMinSpacingPx) {
        result.stride = 16;
    } else {
        result.stride = 0;
    }
    return result;
}

} // namespace beatgridthinning
