#pragma once

#include <QColor>

#include "library/bargrid/bargridstore.h"
#include "skin/legacy/skincontext.h"
#include "util/class.h"
#include "waveform/renderers/waveformrendererabstract.h"

class WaveformRenderBeat : public WaveformRendererAbstract {
  public:
    explicit WaveformRenderBeat(WaveformWidgetRenderer* waveformWidgetRenderer);
    virtual ~WaveformRenderBeat();

    virtual void setup(const QDomNode& node, const SkinContext& context);
    virtual void draw(QPainter* painter, QPaintEvent* event);

  private:
    QColor m_beatColor;
    QColor m_barColor;          // andy-custom IDEA-29: ONE lines
    QColor m_barIrregularColor; // ... when the ONEs jump
    QVector<QLineF> m_beats;
    QVector<QLineF> m_bars; // bar ONEs
    QVector<QLineF> m_ones; // phrase ONEs
    mixxx::bargrid::BarsCache m_barsCache;

    DISALLOW_COPY_AND_ASSIGN(WaveformRenderBeat);
};
