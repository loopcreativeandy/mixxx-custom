#pragma once

#include <QColor>
#include <QObject>
#include <QString>
#include <memory>

#include "widget/andytoast.h"

class ControlObject;
class QWidget;

namespace mixxx {
namespace controllermode {

/// What the APC's +/- pads change in controller mode `slot` (the value the
/// script writes to [Skin],controller_mode_highlight: 1..8, 0 = frame off).
/// Empty for 0, the unused slot 6 and anything unknown.
QString modeName(int slot);

/// Toast border colour for `slot`: yellow for key semitone, orange otherwise
/// (same colours as the skin frames).
QColor modeAccent(int slot);

} // namespace controllermode
} // namespace mixxx

/// andy-custom IDEA-40 (Andy, Hey Clawy voice 2026-12-09): "if I change
/// the thing on the controller, I get a toast: changing speed now, changing
/// key, key fine-grained". The controller script (v27+) already writes the
/// picked mode to [Skin],controller_mode_highlight for its 2-s skin frame;
/// this shows "Controller: <mode>" in the shared toast whenever that value
/// becomes non-zero. The control is created here (before the skin loads) so
/// it exists in every skin, not only in LateNight where frames bind to it.
class ControllerModeToast : public QObject {
    Q_OBJECT
  public:
    static constexpr int kToastMs = 2000;

    explicit ControllerModeToast(QWidget* pMainWindow);
    ~ControllerModeToast() override;

    AndyToast* toast() const {
        return m_pToast.get();
    }
    /// Text of the last toast shown (tests).
    QString lastText() const {
        return m_lastText;
    }

  private:
    void slotModeChanged(double value);

    std::unique_ptr<ControlObject> m_pOwnedMode; // only if nobody made it before
    std::unique_ptr<AndyToast> m_pToast;
    QString m_lastText;
};
