#pragma once

#include <functional>
#include <vector>

#include "track/lyricwords.h"

class WaveformWidgetRenderer;

/// The strip with the lyrics at the top of a waveform (andy-custom, CP242): what goes
/// where. Drawn by allshader::WaveformRendererLyrics, the look is VirtualDJ's: every word
/// starts where it is sung, the words of one phrase share a band, a word that has too
/// little room is cut off where the next one begins.
namespace lyricsstrip {

constexpr int kDefaultTextSize = 16;
constexpr int kMinTextSize = 8;
constexpr int kMaxTextSize = 40;

/// Text size in pixels for a waveform `breadth` pixels high: as wanted, smaller on a low
/// waveform, 0 = no room at all.
int textSize(float breadth, int wanted);
/// Height of the strip for that text size.
float height(int textSize);

/// The words to show for the loaded song; nullptr if it has none or they are switched off.
LyricWordsPointer shownWords(const WaveformWidgetRenderer& renderer);
/// Pixels the strip takes away at the top; 0 = no strip. `breadth` is the room of the
/// moving waveform, half of the widget in slip mode.
float topInset(const WaveformWidgetRenderer& renderer, float breadth);

/// The word sung at `seconds`, or -1 in a pause. It stays lit a moment longer.
int wordAt(const std::vector<LyricWord>& words, double seconds);

struct Item {
    int word;
    float x;
    /// Less than the width of the text = cut off.
    float width;
};
struct Band {
    float left;
    float right;
};
struct Layout {
    std::vector<Item> items;
    std::vector<Band> bands;
};

/// `xOf` = place of a time on the screen, `textWidth` = width of a word when nothing is
/// cut off. Only what can be seen between 0 and `length`; `firstSecond` = time at x = 0.
Layout layout(const std::vector<LyricWord>& words,
        double firstSecond,
        float length,
        const std::function<float(double)>& xOf,
        const std::function<float(int)>& textWidth);

} // namespace lyricsstrip
