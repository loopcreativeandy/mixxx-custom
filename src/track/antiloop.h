#pragma once

#include <QString>

#include "track/cue.h"
#include "util/color/rgbcolor.h"

/// andy-custom CP142: anti-loops (IDEA-22).
///
/// An anti-loop is a saved loop (CueType::Loop in a hotcue slot) whose label
/// starts with kMarker. While it is armed (hotcue pressed, runtime only, off
/// after load) playback skips from its start to its end. Storing it as a plain
/// loop with a label marker keeps the database untouched: official Mixxx just
/// shows a normal saved loop named "🚫 ...".
namespace andyantiloop {

// CP146 (Andy 2026-11-24): marker is now the no-entry sign; CP142 labels
// with the old skip sign keep working and are rewritten on the next toggle/edit.
inline const QString kMarker = QString::fromUtf8("\xF0\x9F\x9A\xAB"); // U+1F6AB no entry sign
inline const QString kLegacyMarker = QString::fromUtf8("\xE2\x8F\xAD"); // U+23ED (CP142)
inline constexpr mixxx::RgbColor kColor = mixxx::RgbColor(0xC50A08); // Mixxx red

/// Length of the marker the label starts with (0 = none).
inline int markerLength(const QString& label) {
    if (label.startsWith(kMarker)) {
        return static_cast<int>(kMarker.size());
    }
    if (label.startsWith(kLegacyMarker)) {
        return static_cast<int>(kLegacyMarker.size());
    }
    return 0;
}

inline bool labelHasMarker(const QString& label) {
    return markerLength(label) > 0;
}

inline bool isAntiLoop(const Cue& cue) {
    return cue.getType() == mixxx::CueType::Loop && labelHasMarker(cue.getLabel());
}

/// The label without the marker (what the user edits).
inline QString plainLabel(const QString& label) {
    const int len = markerLength(label);
    if (len == 0) {
        return label;
    }
    return label.mid(len).trimmed();
}

inline QString markedLabel(const QString& plain) {
    return plain.isEmpty() ? kMarker : kMarker + QChar(' ') + plain;
}

/// Turns a loop cue into an anti-loop (marker + red) or back (marker removed;
/// the color stays, the user can change it).
inline void setAntiLoop(Cue* pCue, bool enable) {
    const QString plain = plainLabel(pCue->getLabel());
    if (enable) {
        pCue->setLabel(markedLabel(plain));
        pCue->setColor(kColor);
    } else {
        pCue->setLabel(plain);
    }
}

} // namespace andyantiloop
