#include "waveform/renderers/lyricsstrip.h"

#include <algorithm>
#include <cmath>

#include "track/track.h"
#include "waveform/renderers/waveformwidgetrenderer.h"
#include "waveform/waveformwidgetfactory.h"

namespace {

/// Largest share of the waveform's height the text may have.
constexpr float kMaxTextShare = 0.25f;
/// A word stays lit this long after it ended, unless the next one starts.
constexpr double kLitAfterSeconds = 0.25;
/// So that a cut off word doesn't touch the next one.
constexpr float kWordGap = 3.f;
constexpr float kBandPadding = 6.f;
constexpr float kBandGap = 2.f;
/// Less than this of a word is no use.
constexpr float kMinWordWidth = 4.f;

/// First word that starts after `seconds`.
int firstAfter(const std::vector<LyricWord>& words, double seconds) {
    return static_cast<int>(std::upper_bound(words.begin(),
                                    words.end(),
                                    seconds,
                                    [](double t, const LyricWord& word) {
                                        return t < word.startSeconds;
                                    }) -
            words.begin());
}

} // anonymous namespace

namespace lyricsstrip {

int textSize(float breadth, int wanted) {
    const int size = std::min(wanted, static_cast<int>(breadth * kMaxTextShare));
    return size < kMinTextSize ? 0 : size;
}

float height(int textSize) {
    return textSize <= 0 ? 0.f : std::ceil(static_cast<float>(textSize) * 1.5f);
}

LyricWordsPointer shownWords(const WaveformWidgetRenderer& renderer) {
    const TrackPointer& pTrack = renderer.getTrackInfo();
    if (!pTrack || !WaveformWidgetFactory::instance()->isLyricsShown()) {
        return nullptr;
    }
    return pTrack->getLyricWords();
}

float topInset(const WaveformWidgetRenderer& renderer, float breadth) {
    if (!shownWords(renderer)) {
        return 0.f;
    }
    return height(textSize(breadth, WaveformWidgetFactory::instance()->getLyricsTextSize()));
}

int wordAt(const std::vector<LyricWord>& words, double seconds) {
    const int i = firstAfter(words, seconds) - 1;
    if (i < 0 || seconds > words[static_cast<size_t>(i)].endSeconds + kLitAfterSeconds) {
        return -1;
    }
    return i;
}

Layout layout(const std::vector<LyricWord>& words,
        double firstSecond,
        float length,
        const std::function<float(double)>& xOf,
        const std::function<float(int)>& textWidth) {
    Layout result;
    const int count = static_cast<int>(words.size());
    const auto at = [&words](int i) -> const LyricWord& {
        return words[static_cast<size_t>(i)];
    };
    // The phrase that is already running at the left edge starts before it.
    int first = std::max(0, firstAfter(words, firstSecond) - 1);
    while (first > 0 && first < count && at(first - 1).phrase == at(first).phrase) {
        --first;
    }
    while (first < count) {
        const float left = xOf(at(first).startSeconds) - kBandPadding;
        if (left > length) {
            break;
        }
        int next = first;
        float right = left;
        for (; next < count && at(next).phrase == at(first).phrase; ++next) {
            const float x = xOf(at(next).startSeconds);
            // The last word of a phrase ends before the band of the next one.
            const bool isLast = next + 1 < count && at(next + 1).phrase != at(next).phrase;
            const float room = next + 1 < count
                    ? xOf(at(next + 1).startSeconds) - x -
                            (isLast ? 2 * kBandPadding + kBandGap : kWordGap)
                    : length + textWidth(next);
            const float width = std::min(textWidth(next), room);
            right = std::max({right, xOf(at(next).endSeconds), x + std::max(0.f, width)});
            if (width >= kMinWordWidth && x < length && x + width > 0.f) {
                result.items.push_back({next, x, width});
            }
        }
        right += kBandPadding;
        if (next < count) {
            right = std::min(right, xOf(at(next).startSeconds) - kBandPadding - kBandGap);
        }
        if (right > 0.f && right > left) {
            result.bands.push_back({left, right});
        }
        first = next;
    }
    return result;
}

} // namespace lyricsstrip
