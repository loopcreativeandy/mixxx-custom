#pragma once

#include <QColor>
#include <algorithm>
#include <cmath>

#include "track/bargrid.h"
#include "track/beats.h"
#include "waveform/renderers/waveformwidgetrenderer.h"

// Zoomed far out, beat lines crowd into a solid comb. Three levels (andy-custom,
// Andy 2026-12-08 18:36, extends 1205-233729): every beat while beats are at
// least kMinBeatSpacingPx apart; then only the bar ONEs + phrase ONEs while bars
// are at least kMinBarSpacingPx apart; then only the phrase ONEs while phrases
// are at least that far apart; closer = no lines at all.
//
// andy-custom (IDEA-29 + 2026-12-08): with a bar grid every ONE marks a PHRASE
// start (4 bars = 16 beats). Phrase ONEs = the bright white line, bar ONEs (every
// 4 beats in between) a grey between that and the beats, beats the greyest. All
// lines 1 px. Without bars (Not 4/4, no beats data) every 4th / 16th beat is
// kept, counted from the grid's first marker, so they don't hop while scrolling.
namespace beatgridthinning {

/// Every beat while beats are at least this many (logical) pixels apart.
constexpr double kMinBeatSpacingPx = 16.0;
/// Then bars (+ phrases) while bars are at least this far apart, then phrases
/// only while phrases are at least this far apart; closer = no lines.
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
/// Opacity (0..1) of phrase ONE lines: brighter than the beats (0.5 → 0.71, 1 → 1).
inline float barAlpha(float alpha) {
    return std::sqrt(std::max(0.f, alpha));
}

/// Colours (alpha included) of the three line kinds. One helper for both
/// renderers (allshader + legacy QPainter).
struct LineColors {
    QColor beat;
    QColor bar;    // bar ONE: between beat and phrase
    QColor phrase; // phrase ONE: the brightest
};

/// `beatColor` / `oneColor` / `irregularColor` = skin colours (alpha ignored),
/// `alpha` = beat grid opacity 0..1. `withOnes` false = plain grid: every kept
/// line is a beat line in the skin colour. Irregular (Andy 2026-12-08): ONEs
/// that keep the bars but break the phrases → only the phrase lines go
/// orange; ONEs that break the bars too → the bar lines go (a duller) orange too.
inline LineColors lineColors(const QColor& beatColor,
        const QColor& oneColor,
        const QColor& irregularColor,
        float alpha,
        bool withOnes,
        bool barIrregular,
        bool phraseIrregular) {
    LineColors colors;
    if (!withOnes) {
        colors.beat = beatColor;
        colors.beat.setAlphaF(alpha);
        colors.bar = colors.beat;
        colors.phrase = colors.beat;
        return colors;
    }
    colors.beat = greyedBeatColor(beatColor);
    const float beatAlpha = greyedBeatAlpha(alpha);
    const float phraseAlpha = barAlpha(alpha);
    colors.beat.setAlphaF(beatAlpha);

    colors.phrase = (barIrregular || phraseIrregular) ? irregularColor : oneColor;
    colors.phrase.setAlphaF(phraseAlpha);

    // Bar ONE: half-way between the greyed beat and the (irregular) ONE colour.
    const QColor& barTop = barIrregular ? irregularColor : oneColor;
    colors.bar = QColor((colors.beat.red() + barTop.red()) / 2,
            (colors.beat.green() + barTop.green()) / 2,
            (colors.beat.blue() + barTop.blue()) / 2);
    colors.bar.setAlphaF((beatAlpha + phraseAlpha) / 2.f);
    return colors;
}

enum class Line {
    Skip,
    Beat,
    Bar,    // a bar ONE (every 4 beats from a ONE), not a phrase start
    Phrase, // a phrase ONE (every 16 beats from a ONE; every ONE marker is one)
};

struct Plan {
    int stride = 1;           // beats per kept line: 1, 4 (bars), 16 (phrases); 0 = nothing
    long long firstIndex = 0; // beat index (from the first marker) of the first beat in range
    const mixxx::bargrid::BarCounter* pBars = nullptr; // nullptr = no ONEs

    Line line(long long index) const {
        if (stride == 0) {
            return Line::Skip;
        }
        if (pBars) {
            const mixxx::bargrid::BarCounter::Pos pos = pBars->at(index);
            if (pos.isPhraseOne()) {
                return Line::Phrase;
            }
            if (pos.isOne()) {
                return stride <= mixxx::bargrid::kBeatsPerBar ? Line::Bar : Line::Skip;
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

/// 1 = every beat, 4 = bars (+ phrases), 16 = phrases only, 0 = nothing
/// (beats `pxPerBeat` pixels apart).
inline int strideFor(double pxPerBeat) {
    if (pxPerBeat >= kMinBeatSpacingPx) {
        return 1;
    }
    if (pxPerBeat * mixxx::bargrid::kBeatsPerBar >= kMinBarSpacingPx) {
        return mixxx::bargrid::kBeatsPerBar;
    }
    if (pxPerBeat * mixxx::bargrid::kBeatsPerPhrase >= kMinBarSpacingPx) {
        return mixxx::bargrid::kBeatsPerPhrase;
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
