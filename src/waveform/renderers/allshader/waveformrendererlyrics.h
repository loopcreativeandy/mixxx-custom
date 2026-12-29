#pragma once

#include <map>
#include <memory>
#include <vector>

#include "rendergraph/geometrynode.h"
#include "rendergraph/node.h"
#include "track/lyricwords.h"
#include "util/class.h"
#include "waveform/renderers/lyricsstrip.h"
#include "waveform/renderers/waveformrendererabstract.h"

class QDomNode;
class SkinContext;

namespace allshader {
class WaveformRendererLyrics;
} // namespace allshader

/// The sung words at the edge of the moving waveform (andy-custom, CP242). What goes
/// where is in lyricsstrip.h. There are two of these, before and after the waveform is
/// drawn; each draws what the setting puts into its layer. Like the markers, a word is
/// painted once into a texture and then only moved; that happens when it first comes into
/// view, a few words per frame, so loading a song never stutters.
class allshader::WaveformRendererLyrics final : public ::WaveformRendererAbstract,
                                                public rendergraph::Node {
  public:
    enum class Place {
        BehindWaveform,
        InFront,
    };

    WaveformRendererLyrics(WaveformWidgetRenderer* pWaveformWidget, Place place);
    ~WaveformRendererLyrics() override;

    // Pure virtual from WaveformRendererAbstract, not used
    void draw(QPainter* painter, QPaintEvent* event) override final;

    void setup(const QDomNode& node, const SkinContext& skinContext) override;

    /// Once per frame, with the OpenGL context.
    void update() override;

  private:
    void clear();
    /// Text size, screen, song or look changed: everything is painted anew.
    void prepare(const LyricWordsPointer& pWords,
            int textSize,
            int rows,
            int bandOpacity,
            float devicePixelRatio);
    void drawBands(const std::vector<lyricsstrip::Band>& bands, float top, float height);

    const Place m_place;

    rendergraph::GeometryNode* m_pBandsNode;
    rendergraph::Node* m_pWordsParent;
    /// Painted words that are not on the screen right now, by their number in the song.
    std::map<int, std::unique_ptr<rendergraph::BaseNode>> m_resting;

    LyricWordsPointer m_pWords;
    std::vector<float> m_textWidths;
    float m_spaceWidth{};
    int m_textSize{};
    int m_rows{};
    int m_bandOpacity{};
    float m_devicePixelRatio{};

    DISALLOW_COPY_AND_ASSIGN(WaveformRendererLyrics);
};
