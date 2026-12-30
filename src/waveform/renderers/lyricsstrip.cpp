#include "waveform/renderers/lyricsstrip.h"

#include <algorithm>
#include <cmath>

#include "track/track.h"
#include "waveform/renderers/waveformwidgetrenderer.h"
#include "waveform/waveformwidgetfactory.h"

namespace {

/// Largest share of the waveform's height the text may have.
constexpr float kMaxTextShare = 0.4f;
/// A word stays lit this long after it ended, unless the next one starts.
constexpr double kLitAfterSeconds = 0.25;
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
    const Settings& settings = WaveformWidgetFactory::instance()->getLyricsSettings();
    if (!pTrack || !settings.shown || !renderer.isLyricsButtonOn()) {
        return nullptr;
    }
#ifdef __STEM__
    if (!settings.onStems && !pTrack->getStemInfo().isEmpty()) {
        return nullptr;
    }
#endif
    return pTrack->getLyricWords();
}

Insets insets(const WaveformWidgetRenderer& renderer, float breadth) {
    if (!shownWords(renderer)) {
        return {};
    }
    const Settings& settings = WaveformWidgetFactory::instance()->getLyricsSettings();
    const float inset = height(textSize(breadth, settings.textSize));
    return settings.atBottom ? Insets{0.f, inset} : Insets{inset, 0.f};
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
        const std::function<float(int)>& textWidth,
        float spaceWidth) {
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
        const float start = xOf(at(first).startSeconds);
        const float left = start - kBandPadding;
        if (left > length) {
            break;
        }
        int next = first + 1;
        while (next < count && at(next).phrase == at(first).phrase) {
            ++next;
        }
        // Text and band of this phrase end before the band of the next one.
        const bool isLast = next == count;
        const float limit = isLast
                ? 0.f
                : xOf(at(next).startSeconds) - 2 * kBandPadding - kBandGap;
        float right = left;
        float follows = start;
        for (int i = first; i < next; ++i) {
            const float x = std::max(xOf(at(i).startSeconds), follows);
            float width = textWidth(i);
            if (!isLast) {
                width = std::min(width, limit - x);
            }
            follows = x + textWidth(i) + spaceWidth;
            right = std::max({right, x + width, xOf(at(i).endSeconds)});
            if (width >= kMinWordWidth && x < length && x + width > 0.f) {
                result.items.push_back({i, x, width});
            }
        }
        right += kBandPadding;
        if (!isLast) {
            right = std::min(right, limit + kBandPadding);
        }
        if (right > 0.f && right > left) {
            result.bands.push_back({left, right});
        }
        first = next;
    }
    return result;
}

} // namespace lyricsstrip
