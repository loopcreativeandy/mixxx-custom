#include "waveform/renderers/allshader/waveformrendererstem.h"

#include <QFont>
#include <QImage>
#include <QOpenGLTexture>
#include <array>

#include "control/controlproxy.h"
#include "engine/channels/enginedeck.h"
#include "engine/engine.h"
#include "rendergraph/material/rgbamaterial.h"
#include "rendergraph/vertexupdaters/rgbavertexupdater.h"
#include "track/track.h"
#include "util/assert.h"
#include "util/math.h"
#include "waveform/renderers/waveformwidgetrenderer.h"
#include "waveform/waveform.h"
#include "waveform/waveformwidgetfactory.h"

namespace {
#ifdef __SCENEGRAPH__
// FIXME this is a workaround an issue with waveform only drawing partially in
// SG. The workaround is to reduce the the number of vertices, by reducing the
// precision of waveform strips.
const float kPixelPerStrip = 2;
#else
const float kPixelPerStrip = 1;
#endif
} // namespace

using namespace rendergraph;

namespace allshader {

WaveformRendererStem::WaveformRendererStem(
        WaveformWidgetRenderer* waveformWidget,
        ::WaveformRendererAbstract::PositionSource type)
        : WaveformRendererSignalBase(waveformWidget),
          m_isSlipRenderer(type == ::WaveformRendererAbstract::Slip),
          m_splitStemTracks(false),
          m_outlineOpacity(0.15f),
          m_opacity(0.75f),
          m_eqGhost(true) {
    initForRectangles<RGBAMaterial>(0);
    setUsePreprocess(true);
}

void WaveformRendererStem::onSetup(const QDomNode&) {
}

bool WaveformRendererStem::init() {
    // Initialize the EQ/filter control proxies used by getGains(). Without
    // this, m_pEQEnabled stays null and the getGains() call in
    // preprocessInner() crashes.
    if (!::WaveformRendererSignalBase::init()) {
        return false;
    }
    for (int stemIdx = 0; stemIdx < mixxx::kMaxSupportedStems; stemIdx++) {
        QString stemGroup = EngineDeck::getGroupForStem(m_waveformRenderer->getGroup(), stemIdx);
        m_pStemGain.emplace_back(
                std::make_unique<ControlProxy>(stemGroup,
                        QStringLiteral("volume")));
        m_pStemMute.emplace_back(
                std::make_unique<ControlProxy>(stemGroup,
                        QStringLiteral("mute")));
        // F1: each stem's own quick effect (filter) shows in its strip.
        m_pStemQuickFilter.emplace_back(std::make_unique<QuickFilterControls>(stemGroup));
        auto bringToForeground = [this, stemIdx](double) {
            if (!m_reorderOnChange) {
                return;
            }
            m_stackOrder.removeAll(stemIdx);
            m_stackOrder.append(stemIdx);
        };
        m_pStemGain.back()->connectValueChanged(this, bringToForeground);
        m_pStemMute.back()->connectValueChanged(this, bringToForeground);
    }

    m_stackOrder.resize(mixxx::kMaxSupportedStems);
    std::iota(m_stackOrder.begin(), m_stackOrder.end(), 0);

#ifndef __SCENEGRAPH__
    auto* pWaveformWidgetFactory = WaveformWidgetFactory::instance();
    setSplitStemTracks(pWaveformWidgetFactory->isStemSplitTracks());
    connect(pWaveformWidgetFactory,
            &WaveformWidgetFactory::stemSplitTracksChanged,
            this,
            &WaveformRendererStem::setSplitStemTracks);
    setReorderOnChange(pWaveformWidgetFactory->isStemReorderOnChange());
    connect(pWaveformWidgetFactory,
            &WaveformWidgetFactory::stemReorderOnChangeChanged,
            this,
            &WaveformRendererStem::setReorderOnChange);
    setOutlineOpacity(pWaveformWidgetFactory->getStemOutlineOpacity());
    connect(pWaveformWidgetFactory,
            &WaveformWidgetFactory::stemOutlineOpacityChanged,
            this,
            &WaveformRendererStem::setOutlineOpacity);
    setOpacity(pWaveformWidgetFactory->getStemOpacity());
    connect(pWaveformWidgetFactory,
            &WaveformWidgetFactory::stemOpacityChanged,
            this,
            &WaveformRendererStem::setOpacity);
    setEqGhost(pWaveformWidgetFactory->isEqGhostWaveform());
    connect(pWaveformWidgetFactory,
            &WaveformWidgetFactory::eqGhostWaveformChanged,
            this,
            &WaveformRendererStem::setEqGhost);
#endif
    return true;
}

void WaveformRendererStem::preprocess() {
    if (!preprocessInner()) {
        if (geometry().vertexCount() != 0) {
            geometry().allocate(0);
            markDirtyGeometry();
        }
    }
}

bool WaveformRendererStem::preprocessInner() {
    TrackPointer pTrack = m_waveformRenderer->getTrackInfo();

    if (!pTrack || (m_isSlipRenderer && !m_waveformRenderer->isSlipActive())) {
        return false;
    }

    auto stemInfo = pTrack->getStemInfo();
    // If this track isn't a stem track, skip the rendering
    if (stemInfo.isEmpty()) {
        return false;
    }
    auto positionType = m_isSlipRenderer ? ::WaveformRendererAbstract::Slip
                                         : ::WaveformRendererAbstract::Play;

    ConstWaveformPointer waveform = pTrack->getWaveform();
    if (waveform.isNull()) {
        return false;
    }

    const int dataSize = waveform->getDataSize();
    if (dataSize <= 1) {
        return false;
    }

    const WaveformData* data = waveform->data();
    if (data == nullptr) {
        return false;
    }
    // If this waveform doesn't contain stem data, skip the rendering
    if (!waveform->hasStem()) {
        return false;
    }

    uint selectedStems = m_waveformRenderer->getSelectedStems();

    const float devicePixelRatio = m_waveformRenderer->getDevicePixelRatio();
    const int length = static_cast<int>(m_waveformRenderer->getLength());
    const int pixelLength = static_cast<int>(m_waveformRenderer->getLength() * devicePixelRatio);
    const int stripLength = static_cast<int>(static_cast<float>(pixelLength) / kPixelPerStrip);
    const float invDevicePixelRatio = kPixelPerStrip / devicePixelRatio;
    const float halfStripSize = kPixelPerStrip / 2.0f / devicePixelRatio;

    // See waveformrenderersimple.cpp for a detailed explanation of the frame and index calculation
    const int visualFramesSize = dataSize / 2;
    const double firstVisualFrame =
            m_waveformRenderer->getFirstDisplayedPosition(positionType) * visualFramesSize;
    const double lastVisualFrame =
            m_waveformRenderer->getLastDisplayedPosition(positionType) * visualFramesSize;

    // Represents the # of visual frames per horizontal pixel.
    const double visualIncrementPerPixel =
            (lastVisualFrame - firstVisualFrame) / static_cast<double>(stripLength);

    // Per-band gain from the EQ knobs.
    float allGain(1.0), lowGain(1.0), midGain(1.0), highGain(1.0);
    getGains(&allGain, &lowGain, &midGain, &highGain);

    // F1: per-stem filter on top of the deck filter/EQ (read once per frame).
    std::array<mixxx::quickfilter::BandGains, mixxx::kMaxSupportedStems> stemFilterGains{};
    for (std::size_t i = 0; i < m_pStemQuickFilter.size() && i < stemFilterGains.size(); ++i) {
        stemFilterGains[i] = m_pStemQuickFilter[i]->gains();
    }

    // Whether the waveform carries per-stem low/mid/high band data (older
    // caches only have the overall per-stem amplitude and fall back to the
    // flat stem colors).
    const bool hasStemBands = waveform->hasStemBands();

    const float breadth = static_cast<float>(m_waveformRenderer->getBreadth());
    const float stemBreadth = m_splitStemTracks ? breadth / 4.0f : 0;
    const float halfBreadth = (m_splitStemTracks ? stemBreadth : breadth) / 2.0f;

    const float heightFactor = allGain * halfBreadth / m_maxValue;

    // Effective visual frame for x
    double xVisualFrame = qRound(firstVisualFrame / visualIncrementPerPixel) *
            visualIncrementPerPixel;

    const int numVerticesPerLine = 6; // 2 triangles

    // Two layers per drawn stem per strip, plus the background rectangle.
    // Tracks may declare fewer stems than kMaxSupportedStems; only those get
    // drawn (see the stemIdx bound check below).
    const int numDrawnStems =
            std::min<int>(static_cast<int>(stemInfo.size()), mixxx::kMaxSupportedStems);
    const int reserved = numVerticesPerLine *
            (2 * numDrawnStems * stripLength + 1);

    geometry().setDrawingMode(Geometry::DrawingMode::Triangles);
    geometry().allocate(reserved);
    markDirtyGeometry();

    RGBAVertexUpdater vertexUpdater{geometry().vertexDataAs<Geometry::RGBAColoredPoint2D>()};
    vertexUpdater.addRectangle({0.f,
                                       halfBreadth - 0.5f},
            {static_cast<float>(length),
                    m_isSlipRenderer ? halfBreadth : halfBreadth + 0.5f},
            {0.f, 0.f, 0.f, 0.f});

    const double maxSamplingRange = visualIncrementPerPixel / 2.0;

    for (int visualIdx = 0; visualIdx < stripLength; visualIdx++) {
        for (int stemIdx : std::as_const(m_stackOrder)) {
            // m_stackOrder always spans kMaxSupportedStems entries; a track
            // whose manifest declares fewer stems must not index past its
            // StemInfo list.
            if (stemIdx >= stemInfo.size()) {
                continue;
            }
            const float stemLowGain = lowGain * stemFilterGains[stemIdx].low;
            const float stemMidGain = midGain * stemFilterGains[stemIdx].mid;
            const float stemHighGain = highGain * stemFilterGains[stemIdx].high;
            // Stem is drawn twice with different opacity level, this allow to
            // see the maximum signal by transparency
            for (int layerIdx = 0; layerIdx < 2; layerIdx++) {
                QColor stemColor = stemInfo[stemIdx].getColor();
                float color_r = stemColor.redF(),
                      color_g = stemColor.greenF(),
                      color_b = stemColor.blueF(),
                      color_a = stemColor.alphaF() * (layerIdx ? m_opacity : m_outlineOpacity);
                const int visualFrameStart = std::lround(xVisualFrame - maxSamplingRange);
                const int visualFrameStop = std::lround(xVisualFrame + maxSamplingRange);

                const int visualIndexStart = std::max(visualFrameStart * 2, 0);
                const int visualIndexStop =
                        std::min(std::max(visualFrameStop, visualFrameStart + 1) * 2, dataSize - 1);

                const float fVisualIdx = static_cast<float>(visualIdx) * invDevicePixelRatio;

                // Find the max values for current eq in the waveform data.
                // - Max of left and right
                uchar u8max{};
                uchar u8maxLow{}, u8maxMid{}, u8maxHigh{};
                for (int chn = 0; chn < 2; chn++) {
                    // data is interleaved left / right
                    for (int i = visualIndexStart + chn; i < visualIndexStop + chn; i += 2) {
                        const WaveformData& waveformData = data[i];

                        u8max = math_max(u8max, waveformData.stems[stemIdx].all);
                        if (hasStemBands) {
                            u8maxLow = math_max(u8maxLow,
                                    waveformData.stems[stemIdx].low);
                            u8maxMid = math_max(u8maxMid,
                                    waveformData.stems[stemIdx].mid);
                            u8maxHigh = math_max(u8maxHigh,
                                    waveformData.stems[stemIdx].high);
                        }
                    }
                }

                // Color the strip by its low/mid/high band content (RGB
                // waveform style). The fill layer is always RGB; the faded
                // outline layer keeps the flat stem color ONLY in overlapping
                // mode, where the flat color is the only way to tell the
                // stems apart. In split mode each stem owns its own lane, so
                // identity comes from the position and the ghost is more
                // useful showing the actual frequency content (Andy,
                // 2026-08-05).
                if ((layerIdx || m_splitStemTracks) && hasStemBands) {
                    const float maxLow = static_cast<float>(u8maxLow) * stemLowGain;
                    const float maxMid = static_cast<float>(u8maxMid) * stemMidGain;
                    const float maxHigh = static_cast<float>(u8maxHigh) * stemHighGain;
                    const float red = maxLow * m_rgbLowColor_r +
                            maxMid * m_rgbMidColor_r +
                            maxHigh * m_rgbHighColor_r;
                    const float green = maxLow * m_rgbLowColor_g +
                            maxMid * m_rgbMidColor_g +
                            maxHigh * m_rgbHighColor_g;
                    const float blue = maxLow * m_rgbLowColor_b +
                            maxMid * m_rgbMidColor_b +
                            maxHigh * m_rgbHighColor_b;
                    const float maxComponent = math_max3(red, green, blue);
                    if (maxComponent > 0.f) {
                        color_r = red / maxComponent;
                        color_g = green / maxComponent;
                        color_b = blue / maxComponent;
                    }
                }

                // Cast to float
                float max = static_cast<float>(u8max);

                // Apply the gains
                if (layerIdx) {
                    if (selectedStems) {
                        max *= !(selectedStems & 1 << stemIdx)
                                ? 0.f
                                : 1.f;
                    } else if (!m_pStemMute.empty() && m_pStemMute[stemIdx]->toBool()) {
                        max = 0;
                    } else {
                        float volume = m_pStemGain.empty()
                                ? 1.f
                                : static_cast<float>(m_pStemGain[stemIdx]->get());
                        max *= volume;
                    }

                    // andy-custom CP84: let the EQ scale the filled layer the
                    // way the RGB renderer scales its waveform, so killing a
                    // band actually takes it out of the picture. The outline
                    // layer is drawn unscaled and is left standing as the
                    // ghost - the same affordance a muted stem already has.
                    //
                    // Measured against the per-band *visual* gains (a
                    // preference, not part of the mix) rather than against
                    // 1.0, so that at neutral EQ knobs this comes out exactly
                    // 1.0 and nothing about the existing look changes.
                    if (m_eqGhost && hasStemBands) {
                        const float bandLow = static_cast<float>(u8maxLow);
                        const float bandMid = static_cast<float>(u8maxMid);
                        const float bandHigh = static_cast<float>(u8maxHigh);
                        const float reference =
                                bandLow * static_cast<float>(m_lowVisualGain) +
                                bandMid * static_cast<float>(m_midVisualGain) +
                                bandHigh * static_cast<float>(m_highVisualGain);
                        if (reference > 0.0f) {
                            max *= (bandLow * stemLowGain + bandMid * stemMidGain +
                                           bandHigh * stemHighGain) /
                                    reference;
                        }
                    }
                }

                // In split mode each stem owns a FIXED lane (its manifest
                // index, i.e. the same top-to-bottom order as the stem knobs
                // in the skin); the stack order still governs the drawing
                // order in the overlapping mode. Upstream converged on the
                // same rule (yIndex) and additionally clips each lane's
                // height so a loud stem cannot overdraw its neighbour.
                // yIndex is only meaningful in split mode: overlapping mode
                // has stemBreadth == 0, so the lane offset vanishes there.

                // Lines are thin rectangles
                // shadow
                float height = heightFactor * max;
                if (m_splitStemTracks) {
                    height = std::min(height, halfBreadth);
                }
                const int yIndex = stemIdx;
                vertexUpdater.addRectangle(
                        {fVisualIdx - halfStripSize,
                                yIndex * stemBreadth + halfBreadth - height},
                        {fVisualIdx + halfStripSize,
                                m_isSlipRenderer
                                        ? yIndex * stemBreadth + halfBreadth
                                        : yIndex * stemBreadth + halfBreadth + height},
                        {color_r, color_g, color_b, color_a});
            }
        }

        xVisualFrame += visualIncrementPerPixel;
    }

    DEBUG_ASSERT(reserved == vertexUpdater.index());

    markDirtyMaterial();

    return true;
}

} // namespace allshader
