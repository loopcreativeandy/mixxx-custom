#include "mixer/controllermodetoast.h"

#include "control/controlobject.h"
#include "moc_controllermodetoast.cpp"

namespace mixxx {
namespace controllermode {

QString modeName(int slot) {
    // Slot = note - 0x52 + 1, see MODE_* in the controller script (v21 order).
    switch (slot) {
    case 1:
        return QStringLiteral("Beat jump");
    case 2:
        return QStringLiteral("Move loop");
    case 3:
        return QStringLiteral("Loop size");
    case 4:
        return QStringLiteral("Jump size");
    case 5:
        return QStringLiteral("Tempo");
    case 7:
        return QStringLiteral("Key (semitones)");
    case 8:
        return QStringLiteral("Key (fine)");
    default:
        return QString();
    }
}

QColor modeAccent(int slot) {
    if (slot == 7) {
        return QColor(0xF8, 0xD2, 0x00); // yellow, like the key frame
    }
    return QColor(0xFF, 0x80, 0x00); // orange
}

} // namespace controllermode
} // namespace mixxx

namespace {
const ConfigKey kModeKey(QStringLiteral("[Skin]"), QStringLiteral("controller_mode_highlight"));
} // namespace

ControllerModeToast::ControllerModeToast(QWidget* pMainWindow)
        : m_pToast(std::make_unique<AndyToast>(
                  pMainWindow, QStringLiteral("ControllerModeToast"), kToastMs)) {
    ControlObject* pMode = ControlObject::getControl(kModeKey, ControlFlag::NoWarnIfMissing);
    if (!pMode) {
        m_pOwnedMode = std::make_unique<ControlObject>(kModeKey);
        pMode = m_pOwnedMode.get();
    }
    connect(pMode,
            &ControlObject::valueChanged,
            this,
            &ControllerModeToast::slotModeChanged);
}

ControllerModeToast::~ControllerModeToast() = default;

void ControllerModeToast::slotModeChanged(double value) {
    const int slot = static_cast<int>(value);
    const QString name = mixxx::controllermode::modeName(slot);
    if (name.isEmpty()) {
        return; // 0 = the script's frame timer ran out; no toast for that
    }
    m_lastText = QStringLiteral("Controller: %1").arg(name);
    m_pToast->show(m_lastText, mixxx::controllermode::modeAccent(slot));
}
