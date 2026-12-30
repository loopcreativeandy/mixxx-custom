#include "waveform/renderers/lyricsstrip.h"

#include <algorithm>
#include <cmath>

#include "mixer/playermanager.h"
#include "track/track.h"
#include "waveform/renderers/waveformwidgetrenderer.h"
#include "waveform/waveformwidgetfactory.h"

namespace {

/// Largest share of the waveform's height the text may have, all rows together.
constexpr float kMaxTextShare = 0.4f;
/// A word stays lit this long after it ended, unless the next one starts.
constexpr double kLitAfterSeconds = 0.25;
/// So that a cut off word doesn't touch the next one.
constexpr float kWordGap = 3.f;
constexpr float kBandPadding = 6.f;
constexpr float kBandGap = 2.f;
/// Less than this of a word is no use.
constexpr float kMinWordWidth = 4.f;
/// Standing text: a line comes up this long before it is sung.
constexpr double kComingSeconds = 4.0;
/// Standing text: a line stays at least this long after its end if nothing follows.
constexpr double kStaysSeconds = 0.7;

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

Style styleFrom(int value) {
    return value >= 0 && value <= static_cast<int>(Style::WordsPushed)
            ? static_cast<Style>(value)
            : Settings{}.style;
}

Layer layerFrom(int value) {
    return value >= 0 && value <= static_cast<int>(Layer::Behind)
            ? static_cast<Layer>(value)
            : Settings{}.layer;
}

int rows(Style style) {
    return style == Style::WordsTwoRows || style == Style::StandingTwoLines ? 2 : 1;
}

bool isStanding(Style style) {
    return style == Style::StandingLine || style == Style::StandingTwoLines;
}

int textSize(float breadth, int wanted, int rows) {
    const int size = std::min(wanted,
            static_cast<int>(breadth * kMaxTextShare / static_cast<float>(rows)));
    return size < kMinTextSize ? 0 : size;
}

float height(int textSize) {
    return textSize <= 0 ? 0.f : std::ceil(static_cast<float>(textSize) * 1.5f);
}

QColor bandColor(const QString& group, const QColor& other) {
    int deck = 0;
    if (!PlayerManager::isDeckGroup(group, &deck)) {
        return other;
    }
    return deck % 2 == 1 ? QColor(20, 110, 200) : QColor(200, 25, 45);
}

LyricWordsPointer shownWords(const WaveformWidgetRenderer& renderer) {
    const TrackPointer& pTrack = renderer.getTrackInfo();
    const Settings& settings = WaveformWidgetFactory::instance()->getLyricsSettings();
    if (!pTrack || !settings.shown) {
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
    const int rowCount = rows(settings.style);
    const float inset = static_cast<float>(rowCount) *
            height(textSize(breadth, settings.textSize, rowCount));
    return settings.atBottom ? Insets{0.f, inset} : Insets{inset, 0.f};
}

int wordAt(const std::vector<LyricWord>& words, double seconds) {
    const int i = firstAfter(words, seconds) - 1;
    if (i < 0 || seconds > words[static_cast<size_t>(i)].endSeconds + kLitAfterSeconds) {
        return -1;
    }
    return i;
}

bool isLit(const std::vector<LyricWord>& words, Style style, int word, int sung) {
    if (sung < 0) {
        return false;
    }
    if (style == Style::FirstWords) {
        // It stands for its whole line.
        return words[static_cast<size_t>(word)].phrase == words[static_cast<size_t>(sung)].phrase;
    }
    return word == sung;
}

Layout layout(const std::vector<LyricWord>& words,
        double firstSecond,
        float length,
        const std::function<float(double)>& xOf,
        const std::function<float(int)>& textWidth,
        Style style,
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
    const int rowCount = rows(style);
    // These styles never cut a word off for the sake of the next one.
    const bool isWhole = style == Style::Lines || style == Style::WordsPushed;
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
        const int end = style == Style::FirstWords ? first + 1 : next;
        float right = left;
        float follows = start;
        for (int i = first; i < end; ++i) {
            float x = follows;
            if (style != Style::Lines) {
                x = xOf(at(i).startSeconds);
                if (style == Style::WordsPushed) {
                    x = std::max(x, follows);
                }
            }
            float width = textWidth(i);
            if (!isWhole && i + rowCount < end) {
                width = std::min(width, xOf(at(i + rowCount).startSeconds) - x - kWordGap);
            } else if (!isLast) {
                width = std::min(width, limit - x);
            }
            follows = x + textWidth(i) + spaceWidth;
            right = std::max(right, x + std::max(0.f, width));
            if (style != Style::Lines && style != Style::FirstWords) {
                right = std::max(right, xOf(at(i).endSeconds));
            }
            if (width >= kMinWordWidth && x < length && x + width > 0.f) {
                result.items.push_back({i, x, width, (i - first) % rowCount});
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

Layout standingLayout(const std::vector<LyricWord>& words,
        double seconds,
        float length,
        const std::function<float(int)>& textWidth,
        int rows,
        float spaceWidth) {
    Layout result;
    const int count = static_cast<int>(words.size());
    const auto at = [&words](int i) -> const LyricWord& {
        return words[static_cast<size_t>(i)];
    };
    const float room = length - 2 * kBandPadding;
    // A line = the words of a phrase, or as many of them as there is room for.
    const auto widthOf = [&](int first, int end) {
        float width = 0.f;
        for (int i = first; i < end; ++i) {
            width += textWidth(i) + (i > first ? spaceWidth : 0.f);
        }
        return width;
    };
    const auto endOfLine = [&](int first) {
        int end = first + 1;
        float width = textWidth(first);
        while (end < count && at(end).phrase == at(first).phrase) {
            width += spaceWidth + textWidth(end);
            if (width > room) {
                break;
            }
            ++end;
        }
        return end;
    };

    int first = 0;
    const int current = firstAfter(words, seconds) - 1;
    if (current >= 0) {
        first = current;
        while (first > 0 && at(first - 1).phrase == at(first).phrase) {
            --first;
        }
        int end = endOfLine(first);
        while (end <= current) {
            first = end;
            end = endOfLine(first);
        }
        if (seconds > at(end - 1).endSeconds + kStaysSeconds) {
            first = end; // it is over
        }
    }
    float left = length;
    float right = 0.f;
    for (int row = 0; row < rows && first < count; ++row) {
        if (at(first).startSeconds - seconds > kComingSeconds) {
            break;
        }
        const int end = endOfLine(first);
        const float width = std::min(room, widthOf(first, end));
        float x = std::floor((length - width) / 2.f);
        left = std::min(left, x);
        right = std::max(right, x + width);
        for (int i = first; i < end; ++i) {
            result.items.push_back({i, x, std::min(room, textWidth(i)), row});
            x += textWidth(i) + spaceWidth;
        }
        first = end;
    }
    if (!result.items.empty()) {
        result.bands.push_back({left - kBandPadding, right + kBandPadding});
    }
    return result;
}

} // namespace lyricsstrip
