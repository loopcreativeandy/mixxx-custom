#pragma once

#include <QColor>
#include <functional>
#include <vector>

#include "track/lyricwords.h"

class WaveformWidgetRenderer;

/// The strip with the lyrics at the edge of a waveform (andy-custom, CP242): what goes
/// where. Drawn by allshader::WaveformRendererLyrics. The words of one phrase share a
/// band. The styles (CP245, CP246) are there to be tried out.
namespace lyricsstrip {

constexpr int kDefaultTextSize = 16;
constexpr int kMinTextSize = 8;
constexpr int kMaxTextSize = 60;
constexpr int kDefaultBandOpacity = 60;

/// Saved as numbers in mixxx.cfg: don't renumber.
enum class Style {
    /// Every word where it is sung, cut off where the next one begins.
    Words = 0,
    /// The same in two rows by turns, so a word has room until the next but one.
    WordsTwoRows = 1,
    /// Every line starts where it is sung, its words follow like normal text.
    Lines = 2,
    /// Only the first word of each line.
    FirstWords = 3,
    /// The line being sung, in the middle, doesn't move with the waveform.
    StandingLine = 4,
    /// The same with the next line below.
    StandingTwoLines = 5,
    /// As in VirtualDJ: every word where it is sung, but never before the one in front of
    /// it has ended. Pushed along like that, it is back in place at the next gap.
    WordsPushed = 6,
};

/// What the waveform is drawn over.
enum class Layer {
    /// Nothing: words and band are in front of it.
    InFront = 0,
    /// Only the band.
    BandBehind = 1,
    /// The band and the words.
    Behind = 2,
};

struct Settings {
    bool shown = true;
    bool onStems = true;
    bool atBottom = true;
    Style style = Style::Words;
    Layer layer = Layer::BandBehind;
    int textSize = kDefaultTextSize;
    /// 0 = no band, 100 = nothing shines through.
    int bandOpacity = kDefaultBandOpacity;
};

/// Numbers from mixxx.cfg that don't exist become the default.
Style styleFrom(int value);
Layer layerFrom(int value);

int rows(Style style);
/// The text stays where it is instead of moving with the waveform.
bool isStanding(Style style);

/// Text size in pixels for a waveform `breadth` pixels high: as wanted, smaller on a low
/// waveform, 0 = no room at all.
int textSize(float breadth, int wanted, int rows = 1);
/// Height of one row for that text size.
float height(int textSize);

/// Colour of the band: blue for the decks on the left (1, 3), red for those on the right
/// (2, 4), `other` for everything else. Only its hue and saturation count.
QColor bandColor(const QString& group, const QColor& other);

/// The words to show for the loaded song; nullptr if it has none or they are switched off.
LyricWordsPointer shownWords(const WaveformWidgetRenderer& renderer);
/// Pixels the strip takes away from the marker labels; 0 = no strip there.
struct Insets {
    float top = 0.f;
    float bottom = 0.f;
};
/// `breadth` is the room of the moving waveform, half of the widget in slip mode.
Insets insets(const WaveformWidgetRenderer& renderer, float breadth);

/// The word sung at `seconds`, or -1 in a pause. It stays lit a moment longer.
int wordAt(const std::vector<LyricWord>& words, double seconds);
/// Whether `word` is shown lit while `sung` (from wordAt) is sung.
bool isLit(const std::vector<LyricWord>& words, Style style, int word, int sung);

struct Item {
    int word;
    float x;
    /// Less than the width of the text = cut off.
    float width;
    int row = 0;
};
struct Band {
    float left;
    float right;
};
struct Layout {
    std::vector<Item> items;
    std::vector<Band> bands;
};

/// The styles that move. `xOf` = place of a time on the screen, `textWidth` = width of a word when nothing is
/// cut off. Only what can be seen between 0 and `length`; `firstSecond` = time at x = 0.
Layout layout(const std::vector<LyricWord>& words,
        double firstSecond,
        float length,
        const std::function<float(double)>& xOf,
        const std::function<float(int)>& textWidth,
        Style style = Style::Words,
        float spaceWidth = 0.f);

/// The styles that stand still, at the moment `seconds`. A line longer than `length` is
/// shown in pieces.
Layout standingLayout(const std::vector<LyricWord>& words,
        double seconds,
        float length,
        const std::function<float(int)>& textWidth,
        int rows,
        float spaceWidth);

} // namespace lyricsstrip
