#include "preferences/cuecolorprofile.h"

#include <algorithm>

#include "preferences/colorpalettesettings.h"
#include "track/bargrid.h"
#include "util/color/predefinedcolorpalettes.h"

namespace {

const QString kControlsGroup = QStringLiteral("[Controls]");
const QString kGroupTagging = QStringLiteral("[CueColorProfile_Tagging]");
const QString kGroupLive = QStringLiteral("[CueColorProfile_Live]");
const QString kAutoHotcue = QStringLiteral("auto_hotcue_colors");
const QString kAutoLoop = QStringLiteral("auto_loop_colors");
const QString kHotcueIndex = QStringLiteral("HotcueDefaultColorIndex");
const QString kLoopIndex = QStringLiteral("LoopDefaultColorIndex");

void copyKeys(const UserSettingsPointer& pConfig, const QString& from, const QString& to) {
    pConfig->setValue(ConfigKey(to, kAutoHotcue),
            pConfig->getValue(ConfigKey(from, kAutoHotcue), false));
    pConfig->setValue(ConfigKey(to, kHotcueIndex),
            pConfig->getValue(ConfigKey(from, kHotcueIndex), -1));
    pConfig->setValue(ConfigKey(to, kAutoLoop),
            pConfig->getValue(ConfigKey(from, kAutoLoop), false));
    pConfig->setValue(ConfigKey(to, kLoopIndex),
            pConfig->getValue(ConfigKey(from, kLoopIndex), -1));
}

} // anonymous namespace

namespace andycuecolor {

const ConfigKey kLiveConfigKey(QStringLiteral("[Controls]"), QStringLiteral("CueColorProfileLive"));

bool isLive(const UserSettingsPointer& pConfig) {
    return pConfig->getValue(kLiveConfigKey, false);
}

void switchProfile(const UserSettingsPointer& pConfig,
        bool fromLive,
        bool toLive,
        int hotcuePaletteSize) {
    if (fromLive == toLive) {
        return;
    }
    copyKeys(pConfig, kControlsGroup, fromLive ? kGroupLive : kGroupTagging);
    const QString& incoming = toLive ? kGroupLive : kGroupTagging;
    if (pConfig->exists(ConfigKey(incoming, kHotcueIndex))) {
        copyKeys(pConfig, incoming, kControlsGroup);
    } else if (toLive) {
        // First time Live: Mixxx stock, what Preferences > Colors shows on a
        // fresh install. Explicit indices, never -1: CueControl maps -1 to the
        // LAST palette color for loops too, while Preferences shows white.
        pConfig->setValue(ConfigKey(kControlsGroup, kAutoHotcue), false);
        pConfig->setValue(ConfigKey(kControlsGroup, kHotcueIndex),
                std::max(hotcuePaletteSize - 1, 0));
        pConfig->setValue(ConfigKey(kControlsGroup, kAutoLoop), false);
        pConfig->setValue(ConfigKey(kControlsGroup, kLoopIndex),
                std::max(hotcuePaletteSize - 2, 0));
    }
    // else: Tagging never stashed (only possible if a config started in
    // Live) -> keep the active colors.
    pConfig->setValue(kLiveConfigKey, toLive);
}

mixxx::RgbColor newCueColor(const UserSettingsPointer& pConfig, bool loop, int hotcueIndex) {
    if (!pConfig) {
        return mixxx::PredefinedColorPalettes::kDefaultCueColor;
    }
    const ColorPalette palette = ColorPaletteSettings(pConfig).getHotcueColorPalette();
    if (pConfig->getValue(ConfigKey(kControlsGroup, loop ? kAutoLoop : kAutoHotcue), false)) {
        return palette.colorForHotcueIndex(hotcueIndex);
    }
    const int index = pConfig->getValue(
            ConfigKey(kControlsGroup, loop ? kLoopIndex : kHotcueIndex), -1);
    if (index < 0 || index >= palette.size()) {
        return palette.defaultColor();
    }
    return palette.at(index);
}

NewCueStyle newCueStyle(const UserSettingsPointer& pConfig, bool loop, int hotcueIndex) {
    namespace bg = mixxx::bargrid;
    NewCueStyle style{newCueColor(pConfig, loop, hotcueIndex), QString()};
    if (!pConfig) {
        return style;
    }
    if (isLive(pConfig)) {
        if (!loop) {
            style.label = bg::uncheckedLabel(QString());
        }
        return style;
    }
    if (loop) {
        if (bg::taggingPadSafeLoop(hotcueIndex)) {
            style.color = bg::kSafeLoopColor;
        }
        return style;
    }
    const bg::MarkerKind kind = bg::taggingPadKind(hotcueIndex);
    if (const auto color = bg::markerColor(kind)) {
        style.color = *color;
        style.label = bg::markedLabel(kind, QString());
    }
    return style;
}

} // namespace andycuecolor
