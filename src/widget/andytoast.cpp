#include "widget/andytoast.h"

#include <QLabel>
#include <QWidget>

#include "moc_andytoast.cpp"

AndyToast::AndyToast(QWidget* pMainWindow, const QString& objectName, int defaultMs)
        : m_pMainWindow(pMainWindow),
          m_objectName(objectName),
          m_defaultMs(defaultMs) {
    m_timer.setSingleShot(true);
    connect(&m_timer, &QTimer::timeout, this, &AndyToast::hide);
}

AndyToast::~AndyToast() {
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
    m_pLabel->move((m_pMainWindow->width() - m_pLabel->width()) / 2,
            m_pMainWindow->height() / 3 - m_pLabel->height() / 2);
    m_pLabel->raise();
    m_pLabel->show();
    m_timer.start(ms > 0 ? ms : m_defaultMs);
}

void AndyToast::hide() {
    m_timer.stop();
    if (m_pLabel) {
        m_pLabel->hide();
    }
}

bool AndyToast::isVisible() const {
    return m_pLabel && m_pLabel->isVisible();
}
