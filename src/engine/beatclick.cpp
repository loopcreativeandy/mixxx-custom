#include "engine/beatclick.h"

#include <algorithm>
#include <cmath>

#include "effects/backends/builtin/metronomeclick.h"
#include "engine/effects/groupfeaturestate.h"
#include "engine/engine.h"
#include "util/fpclassify.h"
#include "util/sample.h"

namespace {

// Fallback click for sample rates the shipped metronome recording does not
// cover: a short decaying sine burst. Sharp enough on the attack to judge
// alignment against a kick drum.
constexpr double kSynthSeconds = 0.03;
constexpr double kSynthFrequency = 2000.0;
constexpr double kSynthDecaySeconds = 0.006;
constexpr double kSynthAmplitude = 0.5;

// andy-custom accents (Andy voice 2026-12-08 18:59 picked sample "v3"):
// bar ONE = the click played a fifth higher (1.5x faster) and a bit louder;
// phrase ONE = the click plus a short high pip (C7 + its octave, 1 ms attack).
constexpr double kBarPitchRatio = 1.5;
constexpr double kBarGain = 1.25;
constexpr double kPipFrequency = 2093.0;
constexpr double kPipOvertoneGain = 0.2;
constexpr double kPipSeconds = 0.12;
constexpr double kPipDecaySeconds = 0.03;
constexpr double kPipAttackSeconds = 0.001;
constexpr double kPipAmplitude = 0.45;
// How close (frames) a beat has to be to a stored ONE position to count as it.
constexpr double kOneToleranceFrames = 2.0;

bool containsNear(const std::vector<double>& sorted, double frame) {
    const auto it = std::lower_bound(sorted.begin(), sorted.end(), frame - kOneToleranceFrames);
    return it != sorted.end() && *it <= frame + kOneToleranceFrames;
}

// Both helpers mirror the ones in metronomeeffect.cpp, which computes the same
// click placement for the Metronome effect. Kept separate to avoid changing
// upstream files.
std::size_t playMonoSamplesWithGain(std::span<const CSAMPLE> monoSource,
        std::span<CSAMPLE> output,
        CSAMPLE_GAIN gain) {
    const std::size_t outputBufferFrames = output.size() / mixxx::kEngineChannelOutputCount;
    const std::size_t framesPlayed = std::min(monoSource.size(), outputBufferFrames);
    SampleUtil::addMonoToStereoWithGain(gain,
            output.data(),
            monoSource.data(),
            static_cast<SINT>(framesPlayed));
    return framesPlayed;
}

/// Returns the part of the output buffer that starts on the beat which fell
/// into this buffer, or an empty span when no beat did.
std::span<CSAMPLE> beatOutput(double beatFractionBufferEnd,
        const GroupFeatureBeatLength& beatLengthAndScratch,
        mixxx::audio::SampleRate sampleRate,
        std::span<CSAMPLE> output) {
    if (beatLengthAndScratch.scratch_rate == 0.0) {
        // Stopped or scratching to a standstill.
        return {};
    }
    const double beatLength = beatLengthAndScratch.seconds *
            sampleRate / beatLengthAndScratch.scratch_rate;

    // Playing backwards: the beat we are approaching is the previous one.
    const bool needsPreviousBeat = beatLength < 0;
    const double beatToBufferEndFrames = std::abs(beatLength) *
            (needsPreviousBeat ? (1 - beatFractionBufferEnd) : beatFractionBufferEnd);
    const std::size_t beatToBufferEndSamples =
            static_cast<std::size_t>(beatToBufferEndFrames) *
            mixxx::kEngineChannelOutputCount;

    if (beatToBufferEndSamples <= output.size()) {
        return output.last(beatToBufferEndSamples);
    }
    return {};
}

} // namespace

void BeatClick::reset() {
    m_framesSinceLastClick = kNoClickInFlight;
}

// static
BeatClick::Accent BeatClick::accentAt(const std::vector<double>& barOnes,
        const std::vector<double>& phraseOnes,
        double beatFrame) {
    // Not std::isnan(): -ffast-math removes it (and clang warns about it).
    if (!util_isfinite(beatFrame)) {
        return Accent::Beat;
    }
    if (containsNear(phraseOnes, beatFrame)) {
        return Accent::Phrase;
    }
    if (containsNear(barOnes, beatFrame)) {
        return Accent::Bar;
    }
    return Accent::Beat;
}

void BeatClick::setOnes(std::vector<double> barOnes, std::vector<double> phraseOnes) {
    std::sort(barOnes.begin(), barOnes.end());
    std::sort(phraseOnes.begin(), phraseOnes.end());
    auto pOnes = std::make_shared<const Ones>(Ones{std::move(barOnes), std::move(phraseOnes)});
    std::lock_guard<std::mutex> lock(m_onesMutex);
    // The snapshot replaced here (an older pending one, or the one the engine
    // handed back) is freed here, on the calling (main) thread.
    m_pPendingOnes = std::move(pOnes);
    m_onesPending = true;
}

void BeatClick::pickUpOnes() {
    std::unique_lock<std::mutex> lock(m_onesMutex, std::try_to_lock);
    if (!lock.owns_lock() || !m_onesPending) {
        return;
    }
    std::swap(m_pOnes, m_pPendingOnes);
    m_onesPending = false;
}

std::span<const CSAMPLE> BeatClick::accentSamples(
        Accent accent, mixxx::audio::SampleRate sampleRate) {
    const std::span<const CSAMPLE> click = clickSamples(sampleRate);
    if (accent == Accent::Beat || click.empty()) {
        return click;
    }
    if (m_accentRate != sampleRate) {
        // Bar: the click resampled (linear) a fifth up, a bit louder.
        const auto barFrames = static_cast<std::size_t>(
                static_cast<double>(click.size()) / kBarPitchRatio);
        m_barClick.resize(barFrames);
        for (std::size_t i = 0; i < barFrames; ++i) {
            const double pos = static_cast<double>(i) * kBarPitchRatio;
            const auto j = static_cast<std::size_t>(pos);
            const double frac = pos - static_cast<double>(j);
            const double a = click[j];
            const double b = j + 1 < click.size() ? click[j + 1] : 0.0;
            m_barClick[i] = static_cast<CSAMPLE>(kBarGain * (a + (b - a) * frac));
        }
        // Phrase: the click with a short high pip on top.
        const auto pipFrames = static_cast<std::size_t>(sampleRate * kPipSeconds);
        m_phraseClick.assign(std::max(pipFrames, click.size()), 0.0f);
        std::copy(click.begin(), click.end(), m_phraseClick.begin());
        for (std::size_t i = 0; i < pipFrames; ++i) {
            const double t = static_cast<double>(i) / sampleRate;
            const double envelope = std::exp(-t / kPipDecaySeconds) *
                    std::min(1.0, t / kPipAttackSeconds);
            const double tone = std::sin(2.0 * M_PI * kPipFrequency * t) +
                    kPipOvertoneGain * std::sin(2.0 * M_PI * 2.0 * kPipFrequency * t);
            m_phraseClick[i] += static_cast<CSAMPLE>(kPipAmplitude * envelope * tone);
        }
        m_accentRate = sampleRate;
    }
    return accent == Accent::Bar ? std::span<const CSAMPLE>(m_barClick)
                                 : std::span<const CSAMPLE>(m_phraseClick);
}

std::span<const CSAMPLE> BeatClick::clickSamples(mixxx::audio::SampleRate sampleRate) {
    switch (sampleRate.value()) {
    case 44100:
    case 48000:
    case 96000:
        // The recording shipped for the Metronome effect.
        return clickForSampleRate(sampleRate);
    default:
        break;
    }

    if (m_synthesizedRate != sampleRate) {
        const auto frames = static_cast<std::size_t>(sampleRate * kSynthSeconds);
        m_synthesizedClick.resize(frames);
        for (std::size_t i = 0; i < frames; ++i) {
            const double t = static_cast<double>(i) / sampleRate;
            m_synthesizedClick[i] = static_cast<CSAMPLE>(kSynthAmplitude *
                    std::sin(2.0 * M_PI * kSynthFrequency * t) *
                    std::exp(-t / kSynthDecaySeconds));
        }
        m_synthesizedRate = sampleRate;
    }
    return m_synthesizedClick;
}

void BeatClick::process(CSAMPLE* pOutput,
        CSAMPLE* pSecondaryOutput,
        std::size_t bufferSize,
        mixxx::audio::SampleRate sampleRate,
        const GroupFeatureState& groupFeatures,
        CSAMPLE_GAIN gain,
        double prevBeatFrame,
        double nextBeatFrame) {
    if (!sampleRate.isValid() || bufferSize == 0) {
        return;
    }
    pickUpOnes();

    if (clickSamples(sampleRate).empty()) {
        return;
    }

    const auto output = std::span<CSAMPLE>(pOutput, bufferSize);
    const auto secondary = pSecondaryOutput
            ? std::span<CSAMPLE>(pSecondaryOutput, bufferSize)
            : std::span<CSAMPLE>();
    const std::size_t framesPerBuffer = bufferSize / mixxx::kEngineChannelOutputCount;

    // Continue a click that started in one of the previous buffers.
    if (m_framesSinceLastClick != kNoClickInFlight) {
        const std::span<const CSAMPLE> inFlight = accentSamples(m_accentInFlight, sampleRate);
        if (m_framesSinceLastClick < inFlight.size()) {
            const auto rest = inFlight.subspan(m_framesSinceLastClick);
            playMonoSamplesWithGain(rest, output, gain);
            if (!secondary.empty()) {
                playMonoSamplesWithGain(rest, secondary, gain);
            }
            m_framesSinceLastClick += framesPerBuffer;
        } else {
            m_framesSinceLastClick = kNoClickInFlight;
        }
    }

    // Without a beatgrid (or a position on it) there is nothing to click on.
    if (!groupFeatures.beat_length.has_value() ||
            !groupFeatures.beat_fraction_buffer_end.has_value()) {
        return;
    }

    const std::span<CSAMPLE> beatSpan = beatOutput(*groupFeatures.beat_fraction_buffer_end,
            *groupFeatures.beat_length,
            sampleRate,
            output);
    if (beatSpan.empty()) {
        return;
    }

    // Forward the beat that just fell into the buffer is the previous one,
    // backwards the next one (beatOutput() measures the same way).
    Accent accent = Accent::Beat;
    if (m_pOnes) {
        const bool backwards = groupFeatures.beat_length->seconds /
                        groupFeatures.beat_length->scratch_rate <
                0;
        accent = accentAt(m_pOnes->bars,
                m_pOnes->phrases,
                backwards ? nextBeatFrame : prevBeatFrame);
    }
    const std::span<const CSAMPLE> click = accentSamples(accent, sampleRate);
    m_accentInFlight = accent;
    const std::size_t framesPlayed = playMonoSamplesWithGain(click, beatSpan, gain);
    if (!secondary.empty()) {
        // Same offset from the end of the buffer, same click.
        playMonoSamplesWithGain(click, secondary.last(beatSpan.size()), gain);
    }
    m_framesSinceLastClick = framesPlayed;
}
