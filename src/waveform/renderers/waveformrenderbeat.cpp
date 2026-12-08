#include "waveform/renderers/waveformrenderbeat.h"

#include <QPainter>

#include "track/track.h"
#include "util/painterscope.h"
#include "waveform/renderers/beatgridthinning.h"
#include "waveform/renderers/waveformwidgetrenderer.h"
#include "widget/wskincolor.h"

class QPaintEvent;

WaveformRenderBeat::WaveformRenderBeat(WaveformWidgetRenderer* waveformWidgetRenderer)
        : WaveformRendererAbstract(waveformWidgetRenderer) {
    m_beats.resize(128);
    m_bars.resize(32);
    m_ones.resize(32);
}

WaveformRenderBeat::~WaveformRenderBeat() {
}

void WaveformRenderBeat::setup(const QDomNode& node, const SkinContext& context) {
    m_beatColor = QColor(context.selectString(node, "BeatColor"));
    m_beatColor = WSkinColor::getCorrectColor(m_beatColor).toRgb();
    // andy-custom (IDEA-29): bar (ONE) lines.
    const QString barColor = context.selectString(node, QStringLiteral("BarColor"));
    m_barColor = barColor.isEmpty()
            ? beatgridthinning::kDefaultBarColor
            : WSkinColor::getCorrectColor(QColor(barColor)).toRgb();
    const QString irregularColor = context.selectString(node, QStringLiteral("BarIrregularColor"));
    m_barIrregularColor = irregularColor.isEmpty()
            ? beatgridthinning::kDefaultBarIrregularColor
            : WSkinColor::getCorrectColor(QColor(irregularColor)).toRgb();
}

void WaveformRenderBeat::draw(QPainter* painter, QPaintEvent* /*event*/) {
    TrackPointer pTrackInfo = m_waveformRenderer->getTrackInfo();

    if (!pTrackInfo) {
        return;
    }

    mixxx::BeatsPointer trackBeats = pTrackInfo->getBeats();
    if (!trackBeats) {
        return;
    }

    int alpha = m_waveformRenderer->getBeatGridAlpha();
    if (alpha == 0) {
        return;
    }
#ifdef MIXXX_USE_QOPENGL
    // Using alpha transparency with drawLines causes a graphical issue when
    // drawing with QPainter on the QOpenGLWindow: instead of individual lines
    // a large rectangle encompassing all beatlines is drawn.
    m_beatColor.setAlphaF(1.f);
    const double barAlpha = 1.0;
#else
    m_beatColor.setAlphaF(alpha/100.0);
    const double barAlpha = alpha / 100.0;
#endif

    const double trackSamples = m_waveformRenderer->getTrackSamples();
    if (trackSamples <= 0) {
        return;
    }

    const float devicePixelRatio = m_waveformRenderer->getDevicePixelRatio();

    const double firstDisplayedPosition =
            m_waveformRenderer->getFirstDisplayedPosition();
    const double lastDisplayedPosition =
            m_waveformRenderer->getLastDisplayedPosition();

    // qDebug() << "trackSamples" << trackSamples
    //          << "firstDisplayedPosition" << firstDisplayedPosition
    //          << "lastDisplayedPosition" << lastDisplayedPosition;

    const auto startPosition = mixxx::audio::FramePos::fromEngineSamplePos(
            firstDisplayedPosition * trackSamples);
    const auto endPosition = mixxx::audio::FramePos::fromEngineSamplePos(
            lastDisplayedPosition * trackSamples);
    // andy-custom (IDEA-29): ONEs from the bar grid (cached, recomputed on change).
    const mixxx::bargrid::TrackBars& bars = m_barsCache.get(pTrackInfo);
    const beatgridthinning::Plan thinning = beatgridthinning::plan(trackBeats,
            m_waveformRenderer,
            startPosition,
            ::WaveformRendererAbstract::Play,
            &bars.counter);
    if (thinning.stride == 0) {
        return;
    }
    auto it = trackBeats->iteratorFrom(startPosition);

    // if no beat do not waste time saving/restoring painter
    if (it == trackBeats->cend() || *it > endPosition) {
        return;
    }

    PainterScope PainterScope(painter);

    painter->setRenderHint(QPainter::Antialiasing);

    // Phrase ONEs brightest, bar ONEs in between, beats greyest (Andy 2026-12-08).
    beatgridthinning::LineColors colors = beatgridthinning::lineColors(m_beatColor,
            m_barColor,
            m_barIrregularColor,
            static_cast<float>(barAlpha),
            thinning.pBars != nullptr,
            bars.irregular,
            bars.phraseIrregular);
#ifdef MIXXX_USE_QOPENGL // alpha must stay 1 there (see above)
    colors.beat.setAlphaF(1.f);
    colors.bar.setAlphaF(1.f);
    colors.phrase.setAlphaF(1.f);
#endif
    const qreal penWidth = std::max(1.0, scaleFactor()); // all lines as wide as beats

    const Qt::Orientation orientation = m_waveformRenderer->getOrientation();
    const float rendererWidth = m_waveformRenderer->getWidth();
    const float rendererHeight = m_waveformRenderer->getHeight();

    int beatCount = 0;
    int barCount = 0;
    int oneCount = 0; // phrase ONEs

    long long beatIndex = thinning.firstIndex;
    for (; it != trackBeats->cend() && *it <= endPosition; ++it, ++beatIndex) {
        const beatgridthinning::Line line = thinning.line(beatIndex);
        if (line == beatgridthinning::Line::Skip) {
            continue;
        }
        double beatPosition = it->toEngineSamplePos();
        double xBeatPoint =
                m_waveformRenderer->transformSamplePositionInRendererWorld(beatPosition);

        xBeatPoint = qRound(xBeatPoint * devicePixelRatio) / devicePixelRatio;

        const int kind = line == beatgridthinning::Line::Phrase
                ? 2
                : (line == beatgridthinning::Line::Bar ? 1 : 0);
        QVector<QLineF>& lines = kind == 2 ? m_ones : (kind == 1 ? m_bars : m_beats);
        int& count = kind == 2 ? oneCount : (kind == 1 ? barCount : beatCount);
        // If we don't have enough space, double the size.
        if (count >= lines.size()) {
            lines.resize(lines.size() * 2);
        }

        if (orientation == Qt::Horizontal) {
            lines[count++].setLine(xBeatPoint, 0.0f, xBeatPoint, rendererHeight);
        } else {
            lines[count++].setLine(0.0f, xBeatPoint, rendererWidth, xBeatPoint);
        }
    }

    // Make sure to use constData to prevent detaches! Beats first, phrases on top.
    const auto drawKind = [&](const QVector<QLineF>& lines, int count, const QColor& color) {
        if (count <= 0) {
            return;
        }
        QPen pen(color);
        pen.setWidthF(penWidth);
        painter->setPen(pen);
        painter->drawLines(lines.constData(), count);
    };
    drawKind(m_beats, beatCount, colors.beat);
    drawKind(m_bars, barCount, colors.bar);
    drawKind(m_ones, oneCount, colors.phrase);
}
