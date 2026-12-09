#include "mixer/markertypewindow.h"

#include <QAbstractSpinBox>
#include <QApplication>
#include <QKeyEvent>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPointer>
#include <QRegularExpression>
#include <QTextEdit>

#include "moc_markertypewindow.cpp"
#include "preferences/cuecolorprofile.h"
#include "track/bargrid.h"
#include "track/track.h"
#include "widget/andytoast.h"

namespace {

QPointer<MarkerTypeWindow> s_pInstance;

bool typingIntoTextField() {
    const QWidget* pFocus = QApplication::focusWidget();
    return pFocus &&
            (qobject_cast<const QLineEdit*>(pFocus) ||
                    qobject_cast<const QTextEdit*>(pFocus) ||
                    qobject_cast<const QPlainTextEdit*>(pFocus) ||
                    qobject_cast<const QAbstractSpinBox*>(pFocus));
}

QString deckName(const QString& group) {
    static const QRegularExpression kChannel(QStringLiteral("^\\[Channel(\\d+)\\]$"));
    const auto match = kChannel.match(group);
    if (match.hasMatch()) {
        return QObject::tr("Deck %1").arg(match.captured(1));
    }
    return group;
}

} // namespace

MarkerTypeWindow::MarkerTypeWindow(UserSettingsPointer pConfig, QWidget* pMainWindow)
        : m_pConfig(pConfig),
          m_pToast(std::make_unique<AndyToast>(
                  pMainWindow, QStringLiteral("MarkerTypeToast"), kWindowMs)) {
    DEBUG_ASSERT(!s_pInstance);
    s_pInstance = this;
    m_timer.setSingleShot(true);
    m_timer.setInterval(kWindowMs);
    connect(&m_timer, &QTimer::timeout, this, &MarkerTypeWindow::close);
    // M1 (Andy 2026-12-09): arrow down = downbeat. The track table / sidebar eat
    // arrow keys before the KeyboardEventFilter sees them, so while the window is
    // open the application-wide filter takes arrow down first.
    if (qApp) {
        qApp->installEventFilter(this);
    }
}

MarkerTypeWindow::~MarkerTypeWindow() {
    if (s_pInstance == this) {
        s_pInstance = nullptr;
    }
}

// static
void MarkerTypeWindow::noteHotcueSet(
        const TrackPointer& pTrack, int hotcueIndex, const QString& group) {
    MarkerTypeWindow* pWindow = s_pInstance.data();
    if (!pWindow || !pTrack) {
        return;
    }
    QMetaObject::invokeMethod(
            pWindow,
            [pWindow, pWeak = TrackWeakPointer(pTrack), hotcueIndex, group]() {
                if (const TrackPointer pLive = pWeak.lock()) {
                    pWindow->open(pLive, hotcueIndex, group);
                }
            },
            Qt::QueuedConnection);
}

// static
bool MarkerTypeWindow::handleKeyPress(QKeyEvent* pEvent) {
    MarkerTypeWindow* pWindow = s_pInstance.data();
    if (!pWindow || !pWindow->isOpen() || !pEvent || pEvent->isAutoRepeat() ||
            typingIntoTextField()) {
        return false;
    }
    return pWindow->handleKey(pEvent->key(), pEvent->modifiers());
}

bool MarkerTypeWindow::eventFilter(QObject* pObj, QEvent* pEvent) {
    if (pEvent->type() == QEvent::KeyPress && isOpen()) {
        auto* pKeyEvent = static_cast<QKeyEvent*>(pEvent);
        // Arrow keys would move the library / focused widget first: ↓ downbeat,
        // ↑ energy up, → energy down are type keys while the window is open.
        const int key = pKeyEvent->key();
        if ((key == Qt::Key_Down || key == Qt::Key_Up || key == Qt::Key_Right) &&
                handleKeyPress(pKeyEvent)) {
            return true;
        }
    }
    return QObject::eventFilter(pObj, pEvent);
}

void MarkerTypeWindow::open(const TrackPointer& pTrack, int hotcueIndex, const QString& group) {
    const CuePointer pCue = pTrack ? pTrack->findHotcueByIndex(hotcueIndex) : CuePointer();
    if (!pCue) {
        return;
    }
    m_pTrack = pTrack;
    m_hotcueIndex = hotcueIndex;
    m_deckName = deckName(group);
    namespace bg = mixxx::bargrid;
    const bool loop = pCue->getType() == mixxx::CueType::Loop;
    // IDEA-39: a brand-new cue that already has a type got it from its pad.
    const bg::MarkerKind autoKind = loop ? bg::MarkerKind::None : bg::markerKindOf(pCue->getLabel());
    m_replaceAutoType = autoKind != bg::MarkerKind::None;
    QString prompt;
    QColor color(0xFF, 0x80, 0x00);
    if (loop && pCue->getColor() == bg::kSafeLoopColor) {
        prompt = tr("%1 · loop %2 - safe loop").arg(m_deckName).arg(hotcueIndex + 1);
        color = mixxx::RgbColor::toQColor(bg::kSafeLoopColor);
    } else if (loop) {
        prompt = tr("%1 · loop %2 - safe loop? Enter").arg(m_deckName).arg(hotcueIndex + 1);
    } else if (m_replaceAutoType) {
        prompt = tr("%1 · hotcue %2: %3 - other type? %4")
                         .arg(m_deckName)
                         .arg(hotcueIndex + 1)
                         .arg(bg::markerOf(autoKind) + QChar(' ') + bg::markerName(autoKind),
                                 bg::typeKeyHint());
        if (const auto kindColor = bg::markerColor(autoKind)) {
            color = mixxx::RgbColor::toQColor(*kindColor);
        }
    } else if (bg::isUnchecked(*pCue)) {
        prompt = tr("%1 · hotcue %2 (unchecked) - type? %3 · Enter = checked")
                         .arg(m_deckName)
                         .arg(hotcueIndex + 1)
                         .arg(bg::typeKeyHint());
    } else {
        prompt = tr("%1 · hotcue %2 - type? %3")
                         .arg(m_deckName)
                         .arg(hotcueIndex + 1)
                         .arg(bg::typeKeyHint());
    }
    m_pToast->show(prompt, color, kWindowMs);
    m_timer.start();
}

void MarkerTypeWindow::close() {
    m_timer.stop();
    m_pTrack.reset();
    m_hotcueIndex = -1;
    m_replaceAutoType = false;
    m_pToast->hide();
}

bool MarkerTypeWindow::handleKey(int qtKey, Qt::KeyboardModifiers modifiers) {
    if (!isOpen()) {
        return false;
    }
    // Shift/Ctrl/Alt combos are deck shortcuts, never type keys (keypad Enter is fine).
    if ((modifiers & ~Qt::KeypadModifier) != Qt::NoModifier) {
        close();
        return false;
    }
    const CuePointer pCue = m_pTrack->findHotcueByIndex(m_hotcueIndex);
    const mixxx::RgbColor unflagged = andycuecolor::newCueColor(m_pConfig, false, m_hotcueIndex);
    namespace bg = mixxx::bargrid;
    const bg::TypeKeyResult result =
            bg::applyTypeKey(pCue.get(), qtKey, unflagged, m_replaceAutoType);
    if (result != bg::TypeKeyResult::NotHandled) {
        m_replaceAutoType = false;
    }
    const QString cueName = tr("%1 · hotcue %2").arg(m_deckName).arg(m_hotcueIndex + 1);
    switch (result) {
    case bg::TypeKeyResult::NotHandled:
        close();
        return false;
    case bg::TypeKeyResult::Typed:
    case bg::TypeKeyResult::Removed: {
        // N4 (Andy 2026-12-08 12:40): the window stays open for more letters and
        // restarts its 3 s; the toast shows every type the cue has now.
        const QList<bg::MarkerKind> kinds = bg::markerKindsOf(pCue->getLabel());
        QStringList names;
        for (bg::MarkerKind kind : kinds) {
            names.append(bg::markerOf(kind) + QChar(' ') + bg::markerName(kind));
        }
        const auto color = bg::markerColor(bg::markerKindOf(pCue->getLabel()));
        m_pToast->show(cueName + QStringLiteral(": ") +
                        (names.isEmpty() ? tr("no type") : names.join(QStringLiteral(" + "))) +
                        tr(" - more? %1").arg(bg::typeKeyHint()),
                color ? mixxx::RgbColor::toQColor(*color) : QColor(Qt::white),
                kWindowMs);
        m_timer.start();
        return true;
    }
    case bg::TypeKeyResult::SafeLoop:
        close();
        m_pToast->show(cueName + QStringLiteral(": ") + tr("safe loop"),
                mixxx::RgbColor::toQColor(bg::kSafeLoopColor),
                1200);
        return true;
    case bg::TypeKeyResult::Checked:
        close();
        m_pToast->show(cueName + QStringLiteral(": ") + tr("checked"),
                mixxx::RgbColor::toQColor(bg::kNoTypeColor),
                1200);
        return true;
    }
    close();
    return false;
}
