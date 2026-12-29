#pragma once

#include <map>
#include <memory>
#include <vector>

#include "rendergraph/geometrynode.h"
#include "rendergraph/node.h"
#include "track/lyricwords.h"
#include "util/class.h"
#include "waveform/renderers/waveformrendererabstract.h"

class QDomNode;
class SkinContext;

namespace allshader {
class WaveformRendererLyrics;
} // namespace allshader

/// The sung words at the top of the moving waveform (andy-custom, CP242). What goes where
/// is in lyricsstrip.h. Like the markers, a word is painted once into a texture and then
/// only moved; that happens when it first comes into view, a few words per frame, so
/// loading a song never stutters.
class allshader::WaveformRendererLyrics final : public ::WaveformRendererAbstract,
                                                public rendergraph::Node {
  public:
    explicit WaveformRendererLyrics(WaveformWidgetRenderer* pWaveformWidget);
    ~WaveformRendererLyrics() override;

    // Pure virtual from WaveformRendererAbstract, not used
    void draw(QPainter* painter, QPaintEvent* event) override final;

    void setup(const QDomNode& node, const SkinContext& skinContext) override;

    /// Once per frame, with the OpenGL context.
    void update() override;

  private:
    void clear();
    /// Text size, screen or song changed: everything is painted anew.
    void prepare(const LyricWordsPointer& pWords, int textSize, float devicePixelRatio);

    rendergraph::GeometryNode* m_pBandsNode;
    rendergraph::Node* m_pWordsParent;
    /// Painted words that are not on the screen right now, by their number in the song.
    std::map<int, std::unique_ptr<rendergraph::BaseNode>> m_resting;

    LyricWordsPointer m_pWords;
    std::vector<float> m_textWidths;
    int m_textSize{};
    float m_devicePixelRatio{};

    DISALLOW_COPY_AND_ASSIGN(WaveformRendererLyrics);
};
