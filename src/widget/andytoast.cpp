#include "widget/andytoast.h"

#include <QLabel>
#include <QWidget>
#include <algorithm>

#include "moc_andytoast.cpp"

namespace mixxx {
namespace andytoast {

namespace {
// Space kept free below a stacked toast at the window's bottom edge.
constexpr int kBottomMargin = 10;
} // namespace

int stackedTop(int defaultTop, int height, int windowHeight, const QList<Span>& visible) {
    if (visible.isEmpty()) {
        return defaultTop;
    }
    int lowestBottom = visible.first().bottom;
    for (const Span& span : visible) {
        lowestBottom = std::max(lowestBottom, span.bottom);
    }
    const int top = lowestBottom + kStackGap;
    // Too many at once: rather overlap the last one than fall off the window.
    const int maxTop = windowHeight - kBottomMargin - height;
    if (top > maxTop) {
        return std::max(0, maxTop);
    }
    return top;
}

} // namespace andytoast
} // namespace mixxx

QList<AndyToast*> AndyToast::s_shown;

AndyToast::AndyToast(QWidget* pMainWindow, const QString& objectName, int defaultMs)
        : m_pMainWindow(pMainWindow),
          m_objectName(objectName),
          m_defaultMs(defaultMs) {
    m_timer.setSingleShot(true);
    connect(&m_timer, &QTimer::timeout, this, &AndyToast::hide);
}

AndyToast::~AndyToast() {
    s_shown.removeAll(this);
    delete m_pLabel;
}

void AndyToast::show(const QString& text, const QColor& accent, int ms) {
    if (!m_pMainWindow) {
        return;
    }
    if (!m_pLabel) {
        // Owned by the main window; floats over the skin, ignores the mouse.
        m_pLabel = new QLabel(m_pMainWindow);
        m_pLabel->setObjectName(m_objectName);
        m_pLabel->setAttribute(Qt::WA_TransparentForMouseEvents);
        m_pLabel->setFocusPolicy(Qt::NoFocus);
        m_pLabel->setAlignment(Qt::AlignCenter);
        m_pLabel->setTextFormat(Qt::PlainText);
    }
    m_pLabel->setStyleSheet(QStringLiteral(
            "#%1 { background-color: rgba(20, 20, 20, 230);"
            " color: #FFFFFF; font-size: 16px; font-weight: bold;"
            " border: 2px solid %2; border-radius: 6px; padding: 10px 18px; }")
                    .arg(m_objectName, accent.name()));
    m_pLabel->setWordWrap(false);
    m_pLabel->setMinimumWidth(0);
    m_pLabel->setMaximumWidth(QWIDGETSIZE_MAX);
    m_pLabel->setText(text);
    m_pLabel->adjustSize();
    const int maxWidth = m_pMainWindow->width() - 40;
    if (m_pLabel->width() > maxWidth) {
        m_pLabel->setWordWrap(true);
        m_pLabel->setFixedWidth(maxWidth);
        m_pLabel->adjustSize();
    }
    const int left = (m_pMainWindow->width() - m_pLabel->width()) / 2;
    if (m_shown) {
        // Already on screen (e.g. the type window updating its text): stays in
        // its place, toasts below it move down if it grew.
        m_pLabel->move(left, m_pLabel->y());
        resolveOverlaps(m_pMainWindow);
    } else {
        // M2 (Andy 2026-12-09): a toast shown while others are visible goes
        // just below the lowest of them instead of on top of them.
        QList<mixxx::andytoast::Span> visible;
        for (const AndyToast* pOther : std::as_const(s_shown)) {
            if (pOther->m_pMainWindow == m_pMainWindow && pOther->m_pLabel) {
                visible.append({pOther->m_pLabel->y(),
                        pOther->m_pLabel->y() + pOther->m_pLabel->height()});
            }
        }
        const int defaultTop = m_pMainWindow->height() / 3 - m_pLabel->height() / 2;
        m_pLabel->move(left,
                mixxx::andytoast::stackedTop(defaultTop,
                        m_pLabel->height(),
                        m_pMainWindow->height(),
                        visible));
        s_shown.append(this);
        m_shown = true;
    }
    m_pLabel->raise();
    m_pLabel->show();
    m_timer.start(ms > 0 ? ms : m_defaultMs);
}

void AndyToast::resolveOverlaps(QWidget* pMainWindow) {
    // s_shown is in appearance order = top to bottom (each new one went below).
    int prevBottom = -1;
    for (AndyToast* pToast : std::as_const(s_shown)) {
        if (pToast->m_pMainWindow != pMainWindow || !pToast->m_pLabel) {
            continue;
        }
        QLabel* pLabel = pToast->m_pLabel;
        if (prevBottom >= 0 && pLabel->y() < prevBottom + mixxx::andytoast::kStackGap) {
            pLabel->move(pLabel->x(), prevBottom + mixxx::andytoast::kStackGap);
        }
        prevBottom = pLabel->y() + pLabel->height();
    }
}

void AndyToast::hide() {
    m_timer.stop();
    // The others stay where they are (no jumping while he reads them); the
    // next new toast starts at the top again once all are gone.
    s_shown.removeAll(this);
    m_shown = false;
    if (m_pLabel) {
        m_pLabel->hide();
    }
}

bool AndyToast::isVisible() const {
    return m_pLabel && m_pLabel->isVisible();
}

int AndyToast::shownTop() const {
    return m_shown && m_pLabel ? m_pLabel->y() : -1;
}
