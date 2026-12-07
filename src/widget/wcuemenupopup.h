#pragma once

#include "track/bargrid.h"

#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPushButton>

#include "control/pollingcontrolproxy.h"
#include "preferences/colorpalettesettings.h"
#include "track/cue.h"
#include "track/track_decl.h"
#include "util/widgethelper.h"
#include "widget/wcolorpicker.h"

class ControlProxy;

// Custom PushButton which emit a custom signal when right-clicked
class CueTypePushButton : public QPushButton {
    Q_OBJECT
  public:
    explicit CueTypePushButton(QWidget* parent = 0)
            : QPushButton(parent) {
    }

  protected:
    void mousePressEvent(QMouseEvent* e) override;

  signals:
    void rightClicked();
};

class WCueMenuPopup : public QWidget {
    Q_OBJECT
  public:
    WCueMenuPopup(UserSettingsPointer pConfig, QWidget* parent = nullptr);

    void setTrackCueGroup(TrackPointer pTrack, const CuePointer& pCue, const QString& group);

    void setColorPalette(const ColorPalette& palette) {
        if (m_pColorPicker != nullptr) {
            m_pColorPicker->setColorPalette(palette);
        }
    }

    void popup(const QPoint& p) {
        auto parentWidget = qobject_cast<QWidget*>(parent());
        QPoint topLeft = mixxx::widgethelper::mapPopupToScreen(*parentWidget, p, size());
        move(topLeft);
        show();
    }

    void show() {
        setColorPalette(m_colorPaletteSettings.getHotcueColorPalette());
        m_pEditLabel->setFocus();
        emit aboutToShow();
        QWidget::show();
    }

  signals:
    void aboutToHide();
    void aboutToShow();

  private slots:
    void slotEditLabel();
    void slotDeleteCue();
    void slotUpdate();
    /// This slot is called when the saved loop button is being left pressed,
    /// which effectively toggle the cue loop between standard cue and saved
    /// loop. If the cue was never a saved loop, it will use the current
    /// beatloop size to define the saved loop size. If it was previously a
    /// saved loop, it will use the previously known loop size.
    void slotSavedLoopCueAuto();
    /// This slot is called when the saved loop button is being left pressed,
    /// which effectively makes the cue a saved loop and use the current play
    /// position as loop end
    void slotSavedLoopCueManual();
    void slotChangeCueColor(mixxx::RgbColor::optional_t color);
    /// andy-custom CP142: toggle a saved loop between loop and anti-loop.
    void slotAntiLoopToggled();
    /// andy-custom IDEA-29 step 3: flag a plain hotcue as ONE / key-change /
    /// tempo-change marker (clicking the active one removes the flag).
    void slotMarkerClicked(int kind);

  private:
    ColorPaletteSettings m_colorPaletteSettings;
    PollingControlProxy m_pBeatLoopSize;
    PollingControlProxy m_pPlayPos;
    PollingControlProxy m_pTrackSample;
    PollingControlProxy m_pQuantizeEnabled;
    CuePointer m_pCue;
    TrackPointer m_pTrack;

    std::unique_ptr<QLabel> m_pCueNumber;
    std::unique_ptr<QLabel> m_pCuePosition;
    std::unique_ptr<QLineEdit> m_pEditLabel;
    std::unique_ptr<WColorPicker> m_pColorPicker;
    std::unique_ptr<QPushButton> m_pDeleteCue;
    std::unique_ptr<CueTypePushButton> m_pSavedLoopCue;
    std::unique_ptr<QPushButton> m_pAntiLoopCue; // andy-custom CP142
    // andy-custom IDEA-29 step 3 / A4: marker toggles (index = bargrid::MarkerKind - 1)
    std::unique_ptr<QPushButton> m_pMarkerButtons[mixxx::bargrid::kMarkerKindCount];
    std::unique_ptr<QPushButton> m_pCheckedCue; // andy-custom A4
    /// The color an un-flagged marker cue gets back.
    mixxx::RgbColor defaultHotcueColor() const;
    UserSettingsPointer m_pAndyConfig; // andy-custom CP146: loop color on un-mark
    /// andy-custom CP146: the color a new saved loop in this slot would get.
    mixxx::RgbColor defaultLoopColor() const;

  protected:
    void closeEvent(QCloseEvent* event) override;
};
