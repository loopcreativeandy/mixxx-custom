#pragma once

#include <QColor>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>

class QLabel;
class QWidget;

/// andy-custom (A4, 2026-12-07): the floating toast over the main window that
/// loop undo, crowd rating and the marker type window share - a dark box with
/// a coloured border in the upper third, ignores the mouse, hides itself.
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

  private:
    QPointer<QWidget> m_pMainWindow;
    const QString m_objectName;
    const int m_defaultMs;
    QPointer<QLabel> m_pLabel;
    QTimer m_timer;
};
