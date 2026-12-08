#pragma once

#include <cmath>
#include <cstddef>
#include <limits>
#include <memory>
#include <mutex>
#include <span>
#include <vector>

#include "audio/types.h"
#include "util/types.h"

struct GroupFeatureState;

// Range of the [Master],preview_beat_click_gain control, in dB. Shared by the
// engine control and the preferences page.
constexpr double kBeatClickGainMinDb = -24.0;
constexpr double kBeatClickGainMaxDb = 6.0;

/// Mixes a short click onto every beat of the track a deck is playing, so that
/// a beatgrid can be checked by ear instead of by eye: if the clicks and the
/// drums of the track drift apart, the grid (or the BPM) is wrong.
///
/// The beat positions come from the GroupFeatureState the deck collects for the
/// effect chain, i.e. from the same beatgrid the waveform markers are drawn
/// from, already corrected for the deck rate. Nothing is played while the deck
/// is stopped or scratching, or while the track has no beats.
///
/// The class is stateful because a click that starts near the end of one engine
/// buffer has to be continued in the next one.
///
/// andy-custom (Andy voice 2026-12-08 18:59, sample "v3"): with the track's ONEs
/// known (setOnes), the ONE of a bar ticks as the same click a fifth higher and a
/// bit louder, the ONE of a 4-bar phrase as the click with a short high pip on
/// top; every other beat keeps the plain click. No ONEs ("Not 4/4", no grid
/// data) = plain clicks everywhere, as before.
class BeatClick {
  public:
    enum class Accent {
        Beat,
        Bar,
        Phrase,
    };

    /// Which sound the beat at `beatFrame` gets: Bar / Phrase when it lies within
    /// a frame or two of a position in `barOnes` / `phraseOnes` (both sorted).
    static Accent accentAt(const std::vector<double>& barOnes,
            const std::vector<double>& phraseOnes,
            double beatFrame);

    /// Main thread: the frame positions of the loaded track's bar ONEs and phrase
    /// ONEs (sorted; empty = no ONEs). Picked up by the engine thread at its
    /// next buffer without ever blocking it.
    void setOnes(std::vector<double> barOnes, std::vector<double> phraseOnes);

    /// Mixes the click into pOutput, and additionally into pSecondaryOutput
    /// when that is not nullptr (the pre-EQ headphone tap holds a second copy
    /// of the same signal). Both buffers must hold bufferSize samples.
    /// gain is a linear factor applied to the click only.
    /// prevBeatFrame / nextBeatFrame: the deck's beat_prev / beat_next (frames)
    /// at the end of this buffer - the beat that fell into the buffer is the
    /// previous one when playing forward, the next one backwards. NaN = unknown
    /// (plain click).
    void process(CSAMPLE* pOutput,
            CSAMPLE* pSecondaryOutput,
            std::size_t bufferSize,
            mixxx::audio::SampleRate sampleRate,
            const GroupFeatureState& groupFeatures,
            CSAMPLE_GAIN gain,
            double prevBeatFrame = std::nan(""),
            double nextBeatFrame = std::nan(""));

    /// Drops a click that is currently in flight, so that switching the click
    /// off and on again does not resume it mid-sample.
    void reset();

  private:
    // The click sample for this sample rate, either the one shipped with the
    // metronome effect or, for sample rates that does not cover, a synthesized
    // one (built once per sample rate).
    std::span<const CSAMPLE> clickSamples(mixxx::audio::SampleRate sampleRate);
    // The sound for an accent at this sample rate (bar / phrase built from the
    // click once per sample rate).
    std::span<const CSAMPLE> accentSamples(Accent accent, mixxx::audio::SampleRate sampleRate);

    struct Ones {
        std::vector<double> bars;
        std::vector<double> phrases;
    };
    // Engine side: take new ONEs if the main thread published some (try_lock
    // only). The replaced snapshot goes back to the pending slot, so it is
    // freed on the main thread by the next setOnes().
    void pickUpOnes();

    static constexpr std::size_t kNoClickInFlight =
            std::numeric_limits<std::size_t>::max();

    // Frames elapsed since the last click started. kNoClickInFlight when no
    // click is playing.
    std::size_t m_framesSinceLastClick = kNoClickInFlight;

    mixxx::audio::SampleRate m_synthesizedRate;
    std::vector<CSAMPLE> m_synthesizedClick;

    // The sound of the click in flight.
    Accent m_accentInFlight = Accent::Beat;
    mixxx::audio::SampleRate m_accentRate;
    std::vector<CSAMPLE> m_barClick;
    std::vector<CSAMPLE> m_phraseClick;

    std::mutex m_onesMutex;
    std::shared_ptr<const Ones> m_pPendingOnes; // guarded by m_onesMutex
    bool m_onesPending = false;                 // guarded by m_onesMutex
    std::shared_ptr<const Ones> m_pOnes;        // engine thread only
};
