#pragma once

#include <QString>

#include "util/parented_ptr.h"
#include "widget/wcuemenupopup.h"
#include "widget/wpushbutton.h"

/// Pushbutton with hotcue controls and cue menu popup on right-click.
/// This button can be dropped onto other WHotcueButtons to swap their hotcues.
/// Can also be dropped onto WPlayButton in order to easily switch from hotcue
/// previewing to regular play.
/// andy-custom CP212: a mouse click does not preview, a stopped deck stays stopped
/// (unless [Controls],hotcue_click_preview is on).
class WHotcueButton : public WPushButton {
    Q_OBJECT
  public:
    WHotcueButton(QWidget* pParent, const QString& group);

    void setup(const QDomNode& node, const SkinContext& context) override;

    /// The control offered for keyboard shortcuts and controller learning. The
    /// mouse click itself uses hotcue_X_andy_click (andy-custom CP212).
    ConfigKey getLeftClickConfigKey() {
        return createConfigKey(QStringLiteral("activate"));
    }
    ConfigKey getClearConfigKey() {
        return createConfigKey(QStringLiteral("clear"));
    }

    Q_PROPERTY(bool light MEMBER m_bCueColorIsLight);
    Q_PROPERTY(bool dark MEMBER m_bCueColorIsDark);
    Q_PROPERTY(QString type MEMBER m_type);

  protected:
    void mousePressEvent(QMouseEvent* pEvent) override;
    void mouseReleaseEvent(QMouseEvent* pEvent) override;
    void mouseMoveEvent(QMouseEvent* pEvent) override;
    void dragEnterEvent(QDragEnterEvent* pEvent) override;
    void dropEvent(QDropEvent* pEvent) override;
    void restyleAndRepaint() override;

  private slots:
    void slotColorChanged(double color);
    void slotTypeChanged(double type);
    /// andy-custom CP146: hotcue_X_antiloop (0 none, 1 off, 2 armed)
    void slotAntiLoopChanged(double state);

  private:
    ConfigKey createConfigKey(const QString& name);
    void updateStyleSheet();

    /// getCueMenuPopup lazy-loads the popup menu to speed up skin load time.
    /// On skins with many hotcue buttons, popup menu creation time is a
    /// significant source of load latency.
    WCueMenuPopup* getCueMenuPopup();

    const QString m_group;
    int m_hotcue;
    bool m_hoverCueColor;
    parented_ptr<ControlProxy> m_pCoColor;
    parented_ptr<ControlProxy> m_pCoUnchecked; // andy-custom A4
    bool m_unchecked = false;                  // andy-custom A4
    parented_ptr<ControlProxy> m_pCoType;
    parented_ptr<ControlProxy> m_pCoAntiLoop; // andy-custom CP146
    QColor m_cueColor;                        // andy-custom CP146
    int m_antiLoopState = 0;                  // andy-custom CP146
    /// Callers should not use m_pCueMenuPopup directly because it is lazy-loaded.
    /// Use getCueMenuPopup() instead to ensure the menu is populated.
    parented_ptr<WCueMenuPopup> m_pCueMenuPopup;
    int m_cueColorDimThreshold;
    bool m_bCueColorDimmed;
    bool m_bCueColorIsLight;
    bool m_bCueColorIsDark;
    QString m_type;
    QMargins m_dndRectMargins;

    UserSettingsPointer m_pConfig;
};
