#pragma once

#include <QColor>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>

class QLabel;
class QWidget;

namespace mixxx {
namespace andytoast {

/// andy-custom M2 (2026-12-09): gap between stacked toasts, in pixels.
constexpr int kStackGap = 8;

/// One toast already on screen: its top and bottom edge (y, window coordinates).
struct Span {
    int top;
    int bottom;
};

} // namespace andytoast
} // namespace mixxx

Q_DECLARE_TYPEINFO(mixxx::andytoast::Span, Q_PRIMITIVE_TYPE);

namespace mixxx {
namespace andytoast {

/// Top edge for a NEW toast: `defaultTop` when nothing else is showing, else
/// just below the lowest visible toast (later = lower). Clamped so the toast
/// stays inside a window `windowHeight` high (if it fits at all).
int stackedTop(int defaultTop, int height, int windowHeight, const QList<Span>& visible);

} // namespace andytoast
} // namespace mixxx

/// andy-custom (A4, 2026-12-07): the floating toast over the main window that
/// loop undo, crowd rating and the marker type window share - a dark box with
/// a coloured border in the upper third, ignores the mouse, hides itself.
/// M2 (2026-12-09): toasts of different owners no longer cover each other - a
/// toast shown while another is visible goes just below it.
class AndyToast : public QObject {
    Q_OBJECT
  public:
    AndyToast(QWidget* pMainWindow, const QString& objectName, int defaultMs);
    ~AndyToast() override;

    /// Shows `text` for `ms` (<= 0 → the default) with an `accent` border.
    void show(const QString& text,
            const QColor& accent = QColor(0x3F, 0xA9, 0xF5),
            int ms = 0);
    void hide();
    bool isVisible() const;

    /// Top edge in main-window coordinates while shown (tests), else -1.
    int shownTop() const;

  private:
    /// Pushes later toasts down if a re-shown (taller) one now overlaps them.
    static void resolveOverlaps(QWidget* pMainWindow);

    QPointer<QWidget> m_pMainWindow;
    const QString m_objectName;
    const int m_defaultMs;
    QPointer<QLabel> m_pLabel;
    QTimer m_timer;
    bool m_shown = false;

    /// Every shown toast, in the order they appeared (all main windows).
    static QList<AndyToast*> s_shown;
};
