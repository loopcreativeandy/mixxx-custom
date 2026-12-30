#include "waveform/renderers/allshader/waveformrendererlyrics.h"

#include <QFontMetricsF>
#include <QPainter>
#include <QPainterPath>
#include <algorithm>
#include <cmath>

#include "engine/engine.h"
#include "rendergraph/context.h"
#include "rendergraph/geometry.h"
#include "rendergraph/material/texturematerial.h"
#include "rendergraph/texture.h"
#include "rendergraph/vertexupdaters/texturedvertexupdater.h"
#include "track/track.h"
#include "util/roundtopixel.h"
#include "waveform/renderers/waveformwidgetrenderer.h"
#include "waveform/waveformwidgetfactory.h"

using namespace rendergraph;

namespace {

constexpr int kVerticesPerRectangle = 6;
constexpr float kBandRadius = 7.f;
constexpr int kNewWordsPerFrame = 12;
/// Painted words kept although they are out of view (scratching, loops).
constexpr size_t kMaxResting = 300;

const QColor kText(172, 172, 177);
const QColor kSung(255, 255, 255);
/// Dark edge around the letters, so they can be read on top of the waveform.
const QColor kOutline(0, 0, 0, 210);
constexpr float kOutlineWidth = 1.5f;
/// Heard by speech recognition: a bit paler.
constexpr float kHeardOpacity = 0.6f;

QFont fontOf(int textSize) {
    // As the marker labels, see WaveformMark.
    QFont font(QStringLiteral("Open Sans"));
    font.setPixelSize(textSize);
    font.setWeight(QFont::DemiBold);
    return font;
}

/// See the comment in waveformrendermark.cpp on the use of QPainter.
QImage emptyImage(float width, float height, float devicePixelRatio) {
    QImage image(std::max(1, static_cast<int>(std::ceil(width * devicePixelRatio))),
            std::max(1, static_cast<int>(std::ceil(height * devicePixelRatio))),
            QImage::Format_ARGB32_Premultiplied);
    image.setDevicePixelRatio(devicePixelRatio);
    image.fill(Qt::transparent);
    return image;
}

/// One word, twice: above as it stands there, below as it is sung.
class WordNode : public GeometryNode {
  public:
    WordNode(int word,
            Context* pContext,
            const QString& text,
            float width,
            int textSize,
            bool heard,
            float devicePixelRatio)
            : m_word(word),
              m_height(lyricsstrip::height(textSize)) {
        initForRectangles<TextureMaterial>(1);
        QImage image = emptyImage(width + 2 * kOutlineWidth, 2 * m_height, devicePixelRatio);
        m_width = static_cast<float>(image.width()) / devicePixelRatio;
        m_imageHeight = static_cast<float>(image.height()) / devicePixelRatio;
        QPainter painter(&image);
        painter.setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing);
        painter.setFont(fontOf(textSize));
        painter.setOpacity(heard ? kHeardOpacity : 1.f);
        const QFontMetricsF metrics(painter.font());
        const qreal baseline =
                std::round((m_height + metrics.ascent() - metrics.descent()) / 2);
        const auto paint = [&](qreal y, const QColor& color) {
            const QPointF position(kOutlineWidth, y);
            QPainterPath path;
            path.addText(position, painter.font(), text);
            painter.strokePath(path,
                    QPen(kOutline,
                            2 * kOutlineWidth,
                            Qt::SolidLine,
                            Qt::RoundCap,
                            Qt::RoundJoin));
            painter.setPen(color);
            painter.drawText(position, text);
        };
        paint(baseline, kText);
        painter.setOpacity(1.f);
        paint(m_height + baseline, kSung);
        painter.end();
        dynamic_cast<TextureMaterial&>(material())
                .setTexture(std::make_unique<Texture>(pContext, image));
    }

    int word() const {
        return m_word;
    }

    /// `x` and `width` are those of the letters, without their edge.
    void place(float x, float y, float width, bool sung) {
        x -= kOutlineWidth;
        width = std::min(width + 2 * kOutlineWidth, m_width);
        const float top = sung ? m_height / m_imageHeight : 0.f;
        TexturedVertexUpdater vertexUpdater{
                geometry().vertexDataAs<Geometry::TexturedPoint2D>()};
        vertexUpdater.addRectangle({x, y},
                {x + width, y + m_height},
                {0.f, top},
                {width / m_width, top + m_height / m_imageHeight});
        markDirtyGeometry();
    }

  private:
    const int m_word;
    const float m_height;
    float m_width;
    float m_imageHeight;
};

QImage bandImage(QColor color, float height, int opacity, float devicePixelRatio) {
    // Left end, one pixel that is stretched, right end.
    QImage image = emptyImage(2 * kBandRadius + 1.f, height, devicePixelRatio);
    // Dark and see-through in the colour of the deck.
    float h, s, v;
    color.getHsvF(&h, &s, &v);
    color.setHsvF(std::max(0.f, h), s, 0.28f, static_cast<float>(opacity) / 100.f);
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    painter.setBrush(color);
    painter.drawRoundedRect(QRectF(0, 1, 2 * kBandRadius + 1.f, height - 2),
            kBandRadius,
            kBandRadius);
    return image;
}

} // anonymous namespace

allshader::WaveformRendererLyrics::WaveformRendererLyrics(
        WaveformWidgetRenderer* pWaveformWidget, Place place)
        : ::WaveformRendererAbstract(pWaveformWidget),
          m_place(place) {
    auto pBandsNode = std::make_unique<GeometryNode>();
    pBandsNode->initForRectangles<TextureMaterial>(0);
    m_pBandsNode = pBandsNode.get();
    appendChildNode(std::move(pBandsNode));

    auto pWordsParent = std::make_unique<Node>();
    m_pWordsParent = pWordsParent.get();
    appendChildNode(std::move(pWordsParent));
}

allshader::WaveformRendererLyrics::~WaveformRendererLyrics() = default;

void allshader::WaveformRendererLyrics::draw(QPainter* painter, QPaintEvent* event) {
    Q_UNUSED(painter);
    Q_UNUSED(event);
    DEBUG_ASSERT(false);
}

void allshader::WaveformRendererLyrics::setup(
        const QDomNode& node, const SkinContext& skinContext) {
    Q_UNUSED(node);
    Q_UNUSED(skinContext);
    clear();
}

void allshader::WaveformRendererLyrics::clear() {
    m_pWords.reset();
    m_textWidths.clear();
    m_resting.clear();
    if (m_pBandsNode->geometry().vertexCount() != 0) {
        m_pBandsNode->geometry().allocate(0);
        m_pBandsNode->markDirtyGeometry();
    }
}

void allshader::WaveformRendererLyrics::prepare(const LyricWordsPointer& pWords,
        int textSize,
        int rows,
        int bandOpacity,
        float devicePixelRatio) {
    clear();
    m_pWords = pWords;
    m_textSize = textSize;
    m_rows = rows;
    m_bandOpacity = bandOpacity;
    m_devicePixelRatio = devicePixelRatio;
    const QFontMetricsF metrics(fontOf(textSize));
    m_spaceWidth = static_cast<float>(std::ceil(metrics.horizontalAdvance(QChar(' '))));
    m_textWidths.reserve(pWords->words.size());
    for (const LyricWord& word : pWords->words) {
        m_textWidths.push_back(static_cast<float>(
                std::ceil(metrics.horizontalAdvance(word.text)) + 1.0));
    }
    dynamic_cast<TextureMaterial&>(m_pBandsNode->material())
            .setTexture(std::make_unique<Texture>(m_waveformRenderer->getContext(),
                    bandImage(lyricsstrip::bandColor(m_waveformRenderer->getGroup(),
                                      m_waveformRenderer->getWaveformSignalColors()
                                              ->getSignalColor()),
                            static_cast<float>(rows) * lyricsstrip::height(textSize),
                            bandOpacity,
                            devicePixelRatio)));
    m_pBandsNode->markDirtyMaterial();
}

void allshader::WaveformRendererLyrics::drawBands(
        const std::vector<lyricsstrip::Band>& bands, float top, float height) {
    m_pBandsNode->geometry().allocate(static_cast<int>(bands.size()) * 3 * kVerticesPerRectangle);
    TexturedVertexUpdater vertexUpdater{
            m_pBandsNode->geometry().vertexDataAs<Geometry::TexturedPoint2D>()};
    for (const lyricsstrip::Band& band : bands) {
        const float end = std::min(kBandRadius, (band.right - band.left) / 2.f);
        const float textureEnd = end / (2 * kBandRadius + 1.f);
        vertexUpdater.addRectangle({band.left, top},
                {band.left + end, top + height},
                {0.f, 0.f},
                {textureEnd, 1.f});
        vertexUpdater.addRectangle({band.left + end, top},
                {band.right - end, top + height},
                {0.5f, 0.f},
                {0.5f, 1.f});
        vertexUpdater.addRectangle({band.right - end, top},
                {band.right, top + height},
                {1.f - textureEnd, 0.f},
                {1.f, 1.f});
    }
    m_pBandsNode->markDirtyGeometry();
}

void allshader::WaveformRendererLyrics::update() {
    while (auto* pChild = m_pWordsParent->firstChild()) {
        auto pNode = m_pWordsParent->detachChildNode(pChild);
        const int word = static_cast<WordNode*>(pNode.get())->word();
        m_resting.insert_or_assign(word, std::move(pNode));
    }

    const lyricsstrip::Settings& settings = WaveformWidgetFactory::instance()->getLyricsSettings();
    const bool isFront = m_place == Place::InFront;
    const bool hasBands = settings.bandOpacity > 0 &&
            isFront == (settings.layer == lyricsstrip::Layer::InFront);
    const bool hasWords = isFront == (settings.layer != lyricsstrip::Layer::Behind);
    const LyricWordsPointer pWords = hasBands || hasWords
            ? lyricsstrip::shownWords(*m_waveformRenderer)
            : nullptr;
    // While slip is active, the moving waveform has the lower half.
    const float breadth = static_cast<float>(m_waveformRenderer->getBreadth()) /
            (m_waveformRenderer->isSlipActive() ? 2.f : 1.f);
    const float devicePixelRatio = m_waveformRenderer->getDevicePixelRatio();
    const int rows = lyricsstrip::rows(settings.style);
    const int textSize = lyricsstrip::textSize(breadth, settings.textSize, rows);
    const double samplesPerSecond = pWords
            ? m_waveformRenderer->getTrackInfo()->getSampleRate().toDouble() *
                    mixxx::kEngineChannelOutputCount
            : 0.0;
    if (samplesPerSecond <= 0.0 || textSize <= 0) {
        clear();
        return;
    }
    if (pWords != m_pWords || textSize != m_textSize || rows != m_rows ||
            settings.bandOpacity != m_bandOpacity ||
            devicePixelRatio != m_devicePixelRatio) {
        prepare(pWords, textSize, rows, settings.bandOpacity, devicePixelRatio);
    }

    const auto roundToPixel = createFunctionRoundToPixel(devicePixelRatio);
    const float rowHeight = lyricsstrip::height(textSize);
    const float height = static_cast<float>(rows) * rowHeight;
    const float waveformTop = m_waveformRenderer->isSlipActive() ? breadth : 0.f;
    const float top = roundToPixel(
            settings.atBottom ? waveformTop + breadth - height : waveformTop);
    const double nowSeconds = m_waveformRenderer->getTruePosSample() / samplesPerSecond;
    const float length = static_cast<float>(m_waveformRenderer->getLength());
    const auto textWidth = [this](int word) {
        return m_textWidths[static_cast<size_t>(word)];
    };
    const lyricsstrip::Layout layout = lyricsstrip::isStanding(settings.style)
            ? lyricsstrip::standingLayout(
                      m_pWords->words, nowSeconds, length, textWidth, rows, m_spaceWidth)
            : lyricsstrip::layout(
                      m_pWords->words,
                      m_waveformRenderer->getFirstDisplayedPosition() *
                              m_waveformRenderer->getTrackSamples() / samplesPerSecond,
                      length,
                      [&](double seconds) {
                          return roundToPixel(static_cast<float>(
                                  m_waveformRenderer->transformSamplePositionInRendererWorld(
                                          seconds * samplesPerSecond)));
                      },
                      textWidth,
                      settings.style,
                      m_spaceWidth);

    drawBands(hasBands ? layout.bands : std::vector<lyricsstrip::Band>{}, top, height);
    if (!hasWords) {
        return;
    }

    const int sung = lyricsstrip::wordAt(m_pWords->words, nowSeconds);
    int newWords = 0;
    for (const lyricsstrip::Item& item : layout.items) {
        std::unique_ptr<BaseNode> pNode;
        if (const auto it = m_resting.find(item.word); it != m_resting.end()) {
            pNode = std::move(it->second);
            m_resting.erase(it);
        } else if (newWords < kNewWordsPerFrame) {
            ++newWords;
            const auto word = static_cast<size_t>(item.word);
            pNode = std::make_unique<WordNode>(item.word,
                    m_waveformRenderer->getContext(),
                    m_pWords->words[word].text,
                    m_textWidths[word],
                    m_textSize,
                    m_pWords->heard,
                    m_devicePixelRatio);
        } else {
            continue; // next frame
        }
        static_cast<WordNode*>(pNode.get())
                ->place(item.x,
                        top + static_cast<float>(item.row) * rowHeight,
                        item.width,
                        lyricsstrip::isLit(m_pWords->words, settings.style, item.word, sung));
        m_pWordsParent->appendChildNode(std::move(pNode));
    }
    if (m_resting.size() > kMaxResting) {
        m_resting.clear();
    }
}
