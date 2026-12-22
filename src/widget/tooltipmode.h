#pragma once

#include "preferences/constants.h"

class QObject;
class QWidget;

/// andy-custom CP211: which hover tooltips show in each mode of
/// Preferences -> Interface -> Tool tips.
namespace tooltipmode {

/// Marks a widget whose tooltip says which key the deck is in or where a key
/// shift lands. These are the only tooltips left in the KeyOnly mode.
void markAsKeyTooltip(QWidget* pWidget);

/// True if hovering pObject must not show a tooltip in this mode.
bool isSuppressed(mixxx::preferences::Tooltips mode, const QObject* pObject);

} // namespace tooltipmode
