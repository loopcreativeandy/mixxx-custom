#include "widget/tooltipmode.h"

#include <QVariant>
#include <QWidget>

#include "util/assert.h"
#include "widget/wbasewidget.h"

namespace {
constexpr char kKeyTooltipProperty[] = "andyKeyTooltip";
} // namespace

namespace tooltipmode {

void markAsKeyTooltip(QWidget* pWidget) {
    pWidget->setProperty(kKeyTooltipProperty, true);
}

bool isSuppressed(mixxx::preferences::Tooltips mode, const QObject* pObject) {
    switch (mode) {
    case mixxx::preferences::Tooltips::On:
        return false;
    case mixxx::preferences::Tooltips::OnlyInLibrary:
        return dynamic_cast<const WBaseWidget*>(pObject) != nullptr;
    case mixxx::preferences::Tooltips::KeyOnly:
        return !pObject || !pObject->property(kKeyTooltipProperty).toBool();
    case mixxx::preferences::Tooltips::Off:
        return true;
    }
    DEBUG_ASSERT(!"tooltip mode unknown");
    return true;
}

} // namespace tooltipmode
