#include "track/bargrid.h"

#include <iterator>

#include <QCryptographicHash>
#include <QObject>
#include <QStringList>
#include <algorithm>
#include <cmath>
#include <optional>

#include "track/antiloop.h"
#include "track/cueinfo.h"
#include "util/defs.h"

namespace mixxx::bargrid {

namespace {

// Half a frame: iteratorFrom(x) returns the first beat >= x, so stepping back
// half a frame from a beat position lands exactly on that beat.
constexpr audio::FrameDiff_t kHalfFrame = 0.5;

bool isFlaggedCue(const Cue& cue) {
    return markerKindOf(cue.getLabel()) != MarkerKind::None ||
            andyantiloop::isAntiLoop(cue);
}

long long floorDiv(long long a, long long b) {
    long long q = a / b;
    if ((a % b != 0) && ((a < 0) != (b < 0))) {
        --q;
    }
    return q;
}

} // namespace

namespace {
// N4 colour priority (Andy). CP190 (Andy): the grid
// hierarchy chorus/start > phrase > ONE - the strongest type shows its colour
// (a chorus is yellow although it is a phrase and a ONE too).
// Energy markers (Andy 2026-12-09): voice beats the phrase colour; the energy
// markers sit between chorus and voice; ⊘ (not a type) comes last.
constexpr MarkerKind kPriority[] = {MarkerKind::Alert,
        MarkerKind::KeyChange,
        MarkerKind::TempoChange,
        MarkerKind::Drop,
        MarkerKind::Chorus,
        MarkerKind::EnergyUp,
        MarkerKind::EnergyDown,
        MarkerKind::VocalStart,
        MarkerKind::Start,
        MarkerKind::Phrase,
        MarkerKind::One,
        MarkerKind::NoPhrase};

int priorityOf(MarkerKind kind) {
    for (int i = 0; i < static_cast<int>(std::size(kPriority)); ++i) {
        if (kPriority[i] == kind) {
            return i;
        }
    }
    return static_cast<int>(std::size(kPriority));
}

/// The symbols at the start of `label` (no unchecked mark), in label order;
/// `pRest` = what follows them.
QList<MarkerKind> leadingKinds(const QString& label, QString* pRest) {
    QList<MarkerKind> kinds;
    QString rest = label;
    bool found = true;
    while (found) {
        found = false;
        for (MarkerKind kind : kPriority) {
            const QString symbol = markerOf(kind);
            if (rest.startsWith(symbol)) {
                if (!kinds.contains(kind)) {
                    kinds.append(kind);
                }
                rest = rest.mid(symbol.size());
                found = true;
                break;
            }
        }
    }
    if (pRest) {
        *pRest = rest.trimmed();
    }
    return kinds;
}
} // namespace

QList<MarkerKind> markerKindsOf(const QString& rawLabel) {
    // AUTO MARKERS (CP181): an auto-set marker is typed AND unchecked
    // ("◌ ⏱ 123>102") — the kinds sit behind the unchecked mark.
    QList<MarkerKind> kinds = leadingKinds(withoutUncheckedMark(rawLabel), nullptr);
    std::sort(kinds.begin(), kinds.end(), [](MarkerKind a, MarkerKind b) {
        return priorityOf(a) < priorityOf(b);
    });
    return kinds;
}

MarkerKind markerKindOf(const QString& rawLabel) {
    const QList<MarkerKind> kinds = markerKindsOf(rawLabel);
    return kinds.isEmpty() ? MarkerKind::None : kinds.first();
}

bool hasMarkerKind(const QString& label, MarkerKind kind) {
    return kind != MarkerKind::None && markerKindsOf(label).contains(kind);
}

bool isPhraseKind(MarkerKind kind) {
    switch (kind) {
    case MarkerKind::Phrase:
    case MarkerKind::Chorus:
    case MarkerKind::Start:
    case MarkerKind::Drop:
    case MarkerKind::VocalStart:
    case MarkerKind::EnergyUp:
    case MarkerKind::EnergyDown:
        return true;
    default:
        return false;
    }
}

bool isOneKind(MarkerKind kind) {
    return kind == MarkerKind::One || isPhraseKind(kind);
}

namespace {
bool marksPhrase(const QList<MarkerKind>& kinds) {
    return !kinds.contains(MarkerKind::NoPhrase) &&
            std::any_of(kinds.begin(), kinds.end(), isPhraseKind);
}

bool marksOne(const QList<MarkerKind>& kinds) {
    return marksPhrase(kinds) || kinds.contains(MarkerKind::One);
}

/// The type rules after a change (one place for toggle and set):
/// - ⊘ only makes sense next to a type other than ❶ (❶ IS the phrase marker);
/// - a type that is a phrase ONE already implies ❶ and ↓, so their symbols go
///   (CP190 "just mark it as a chorus"; energy markers: also Ⓓ Ⓥ ↗ ↘).
void normaliseKinds(QList<MarkerKind>* pKinds) {
    QList<MarkerKind>& kinds = *pKinds;
    const bool otherPhraseType = std::any_of(kinds.begin(), kinds.end(), [](MarkerKind kind) {
        return kind != MarkerKind::Phrase && isPhraseKind(kind);
    });
    if (!otherPhraseType) {
        kinds.removeAll(MarkerKind::NoPhrase);
    }
    if (otherPhraseType && !kinds.contains(MarkerKind::NoPhrase)) {
        kinds.removeAll(MarkerKind::Phrase);
    }
    if (marksPhrase(kinds)) {
        kinds.removeAll(MarkerKind::One);
    }
}
} // namespace

bool marksOne(const QString& label) {
    return marksOne(markerKindsOf(label));
}

bool marksPhrase(const QString& label) {
    return marksPhrase(markerKindsOf(label));
}

std::optional<mixxx::RgbColor> recolouredMarker(const QString& label, mixxx::RgbColor color) {
    const QList<MarkerKind> kinds = markerKindsOf(label);
    if (kinds.isEmpty()) {
        return std::nullopt;
    }
    // The colour the rules before the energy markers gave this cue: old
    // priority drop > chorus > start > ❶ > ↓ > voice, old colours.
    constexpr MarkerKind kOldPriority[] = {MarkerKind::Alert,
            MarkerKind::KeyChange,
            MarkerKind::TempoChange,
            MarkerKind::Drop,
            MarkerKind::Chorus,
            MarkerKind::Start,
            MarkerKind::Phrase,
            MarkerKind::One,
            MarkerKind::VocalStart};
    MarkerKind oldPrimary = MarkerKind::None;
    for (MarkerKind kind : kOldPriority) {
        if (kinds.contains(kind)) {
            oldPrimary = kind;
            break;
        }
    }
    QList<mixxx::RgbColor> oldColors;
    switch (oldPrimary) {
    case MarkerKind::Drop:
        oldColors = {mixxx::RgbColor(0xFCA6D7)};
        break;
    case MarkerKind::Start:
        // Yellow until IDEA-39, blue since.
        oldColors = {kStartChorusColor, mixxx::RgbColor(0x0044FF)};
        break;
    case MarkerKind::Phrase:
        oldColors = {mixxx::RgbColor(0x0044FF)};
        break;
    default:
        if (const auto old = markerColor(oldPrimary)) {
            oldColors = {*old};
        }
        break;
    }
    const auto wanted = markerColor(kinds.first());
    if (!wanted || *wanted == color || !oldColors.contains(color)) {
        return std::nullopt;
    }
    return wanted;
}

MarkerKind changeKindOf(const QString& label) {
    const QList<MarkerKind> kinds = markerKindsOf(label);
    if (kinds.contains(MarkerKind::KeyChange)) {
        return MarkerKind::KeyChange;
    }
    if (kinds.contains(MarkerKind::TempoChange)) {
        return MarkerKind::TempoChange;
    }
    return kinds.isEmpty() ? MarkerKind::None : kinds.first();
}

QString markerOf(MarkerKind kind) {
    switch (kind) {
    case MarkerKind::One:
        return kOneMarker;
    case MarkerKind::KeyChange:
        return kKeyChangeMarker;
    case MarkerKind::TempoChange:
        return kTempoChangeMarker;
    case MarkerKind::Start:
        return kStartMarker;
    case MarkerKind::Chorus:
        return kChorusMarker;
    case MarkerKind::Phrase:
        return kPhraseMarker;
    case MarkerKind::Drop:
        return kDropMarker;
    case MarkerKind::VocalStart:
        return kVocalStartMarker;
    case MarkerKind::Alert:
        return kAlertMarker;
    case MarkerKind::EnergyUp:
        return kEnergyUpMarker;
    case MarkerKind::EnergyDown:
        return kEnergyDownMarker;
    case MarkerKind::NoPhrase:
        return kNoPhraseMarker;
    case MarkerKind::None:
        break;
    }
    return QString();
}

MarkerKind taggingPadKind(int hotcueIndex) {
    switch (hotcueIndex) {
    case 0:
        return MarkerKind::Start;
    case 1:
    case 2:
    case 6:
    case 7:
        return MarkerKind::Phrase;
    case 3:
    case 4:
    case 5:
        return MarkerKind::Chorus;
    default:
        return MarkerKind::None;
    }
}

bool taggingPadSafeLoop(int hotcueIndex) {
    return hotcueIndex >= 0 && hotcueIndex < 8;
}

std::optional<mixxx::RgbColor> markerColor(MarkerKind kind) {
    switch (kind) {
    case MarkerKind::One:
        return kOneColor;
    case MarkerKind::KeyChange:
    case MarkerKind::TempoChange:
    case MarkerKind::Alert:
        return kMarkerColor;
    case MarkerKind::Start:
        return kStartColor;
    case MarkerKind::Chorus:
        return kStartChorusColor;
    case MarkerKind::Phrase:
        return kPhraseColor;
    case MarkerKind::Drop:
        return kDropColor;
    case MarkerKind::VocalStart:
        return kVocalStartColor;
    case MarkerKind::EnergyUp:
        return kEnergyUpColor;
    case MarkerKind::EnergyDown:
        return kEnergyDownColor;
    case MarkerKind::NoPhrase:
    case MarkerKind::None:
        break;
    }
    return std::nullopt;
}

QString markerName(MarkerKind kind) {
    switch (kind) {
    // CP191 (Andy): ❶ = "Downbeat" (the bar's 1), Ⓟ = "ONE"
    // (the start of a phrase). Names only - symbols, keys, storage unchanged.
    case MarkerKind::One:
        return QObject::tr("Downbeat");
    case MarkerKind::KeyChange:
        return QObject::tr("Key change");
    case MarkerKind::TempoChange:
        return QObject::tr("Tempo change");
    case MarkerKind::Start:
        return QObject::tr("Start");
    case MarkerKind::Chorus:
        return QObject::tr("Chorus");
    case MarkerKind::Phrase:
        return QObject::tr("ONE");
    case MarkerKind::Drop:
        return QObject::tr("Drop");
    case MarkerKind::VocalStart:
        return QObject::tr("Vocal start");
    case MarkerKind::Alert:
        return QObject::tr("Alert");
    case MarkerKind::EnergyUp:
        return QObject::tr("Energy up");
    case MarkerKind::EnergyDown:
        return QObject::tr("Energy down");
    case MarkerKind::NoPhrase:
        return QObject::tr("Not a phrase");
    case MarkerKind::None:
        break;
    }
    return QString();
}

MarkerKind markerKindForKey(int qtKey) {
    switch (qtKey) {
    // M1 (Andy 2026-12-09): 1 = ONE (phrase start), arrow down = downbeat;
    // P stays a silent alias for ONE (its key before M1).
    case Qt::Key_1:
    case Qt::Key_P:
        return MarkerKind::Phrase;
    case Qt::Key_Down:
        return MarkerKind::One;
    case Qt::Key_S:
        return MarkerKind::Start;
    case Qt::Key_C:
        return MarkerKind::Chorus;
    case Qt::Key_D:
        return MarkerKind::Drop;
    case Qt::Key_V:
        return MarkerKind::VocalStart;
    case Qt::Key_W:
        return MarkerKind::Alert;
    case Qt::Key_K:
        return MarkerKind::KeyChange;
    case Qt::Key_T:
        return MarkerKind::TempoChange;
    // Energy markers (Andy 2026-12-09): up = arrow up, out/down = arrow right,
    // N = not a phrase marker.
    case Qt::Key_Up:
        return MarkerKind::EnergyUp;
    case Qt::Key_Right:
        return MarkerKind::EnergyDown;
    case Qt::Key_N:
        return MarkerKind::NoPhrase;
    default:
        break;
    }
    return MarkerKind::None;
}

QString typeKeyHint() {
    return QString::fromUtf8("1 \xE2\x86\x93 \xE2\x86\x91 \xE2\x86\x92 C S D V N K T W");
}

QString migratedMarkerLabel(const QString& label) {
    static const QString kOldDownbeat = QString::fromUtf8("\xE2\x9D\xB6"); // ❶
    static const QString kOldPhrase = QString::fromUtf8("\xE2\x93\x85");   // Ⓟ
    QString out;
    int i = 0;
    while (i < label.size()) {
        const QStringView rest = QStringView(label).mid(i);
        if (rest.startsWith(kOldDownbeat)) {
            out += kOneMarker;
            i += kOldDownbeat.size();
            continue;
        }
        if (rest.startsWith(kOldPhrase)) {
            out += kPhraseMarker;
            i += kOldPhrase.size();
            continue;
        }
        bool kept = rest.startsWith(kUncheckedMark) || rest.startsWith(QChar(' '));
        QString symbol = kept ? QString(rest.at(0)) : QString();
        for (MarkerKind kind : kPriority) {
            if (!kept && kind != MarkerKind::One && kind != MarkerKind::Phrase &&
                    rest.startsWith(markerOf(kind))) {
                symbol = markerOf(kind);
                kept = true;
            }
        }
        if (!kept) {
            break;
        }
        out += symbol;
        i += symbol.size();
    }
    return out + label.mid(i);
}

QString plainLabel(const QString& rawLabel) {
    const QString label = withoutUncheckedMark(rawLabel);
    QString rest;
    if (leadingKinds(label, &rest).isEmpty()) {
        return label;
    }
    return rest;
}

QString markedLabel(MarkerKind kind, const QString& plain) {
    if (kind == MarkerKind::None) {
        return plain;
    }
    return markedLabel(QList<MarkerKind>{kind}, plain);
}

QString markedLabel(const QList<MarkerKind>& kinds, const QString& plain) {
    QString symbols;
    for (MarkerKind kind : kPriority) {
        if (kinds.contains(kind)) {
            symbols += markerOf(kind);
        }
    }
    if (symbols.isEmpty()) {
        return plain;
    }
    return plain.isEmpty() ? symbols : symbols + QChar(' ') + plain;
}

bool toggleMarker(Cue* pCue, MarkerKind kind, mixxx::RgbColor unflaggedColor) {
    if (!pCue || pCue->getType() != mixxx::CueType::HotCue || kind == MarkerKind::None) {
        return false;
    }
    const QString label = pCue->getLabel();
    const bool unchecked = label.startsWith(kUncheckedMark);
    QList<MarkerKind> kinds = markerKindsOf(label);
    const MarkerKind previous = kinds.isEmpty() ? MarkerKind::None : kinds.first();
    if (kind == MarkerKind::NoPhrase && !kinds.contains(kind) &&
            std::none_of(kinds.begin(), kinds.end(), [](MarkerKind other) {
                return other != MarkerKind::Phrase && isPhraseKind(other);
            })) {
        // ⊘ needs a type it switches off (Ⓓ Ⓥ ↗ ↘ Ⓒ Ⓢ); ❶ IS the phrase marker.
        return false;
    }
    bool replacedChorus = false;
    if (kinds.contains(kind)) {
        kinds.removeAll(kind);
    } else {
        kinds.append(kind);
        // ❶ and ⊘ contradict each other: the newer one wins.
        if (kind == MarkerKind::Phrase) {
            kinds.removeAll(MarkerKind::NoPhrase);
            // Andy 2026-12-21: ❶ on a chorus marker makes it a phrase marker -
            // the chorus goes (it would swallow the ❶, Tagging pads 4-6 guess Ⓒ).
            replacedChorus = kinds.removeAll(MarkerKind::Chorus) > 0;
        }
        if (kind == MarkerKind::NoPhrase) {
            kinds.removeAll(MarkerKind::Phrase);
        }
    }
    normaliseKinds(&kinds);
    const QString marked = markedLabel(kinds, plainLabel(label));
    // An unchecked auto marker (typed already) that still has a type stays
    // unchecked; typing a plain unchecked cue checks it (A4).
    pCue->setLabel(unchecked && previous != MarkerKind::None && !kinds.isEmpty() &&
                            !replacedChorus
                    ? uncheckedLabel(marked)
                    : marked);
    const MarkerKind primary = markerKindOf(pCue->getLabel());
    if (const auto color = markerColor(primary)) {
        pCue->setColor(*color);
    } else if (pCue->getColor() == kMarkerColor ||
            (previous != MarkerKind::None && pCue->getColor() == markerColor(previous))) {
        pCue->setColor(unflaggedColor);
    }
    return true;
}

bool setMarker(Cue* pCue, MarkerKind kind, mixxx::RgbColor unflaggedColor) {
    if (!pCue || pCue->getType() != mixxx::CueType::HotCue || kind == MarkerKind::NoPhrase) {
        return false;
    }
    const MarkerKind previous = markerKindOf(pCue->getLabel());
    // A4: a typed cue is checked by definition; un-typing keeps it checked.
    const QString plain = plainLabel(withoutUncheckedMark(pCue->getLabel()));
    pCue->setLabel(markedLabel(kind, plain));
    if (const auto color = markerColor(kind)) {
        pCue->setColor(*color);
    } else if (pCue->getColor() == kMarkerColor ||
            (previous != MarkerKind::None && pCue->getColor() == markerColor(previous))) {
        // Un-flagged: a plain cue in marker colour would still look like a marker.
        pCue->setColor(unflaggedColor);
    }
    return true;
}

bool isUnchecked(const Cue& cue) {
    return cue.getType() == mixxx::CueType::HotCue && cue.getLabel().startsWith(kUncheckedMark);
}

QString withoutUncheckedMark(const QString& label) {
    if (!label.startsWith(kUncheckedMark)) {
        return label;
    }
    return label.mid(kUncheckedMark.size()).trimmed();
}

QString uncheckedLabel(const QString& label) {
    const QString plain = withoutUncheckedMark(label);
    return plain.isEmpty() ? kUncheckedMark : kUncheckedMark + QChar(' ') + plain;
}

bool setUnchecked(Cue* pCue, bool unchecked) {
    if (!pCue || pCue->getType() != mixxx::CueType::HotCue) {
        return false;
    }
    // Typed cues are checked by definition — only auto markers are typed AND
    // unchecked, and they are created that way (autoMarkerLabel). Checking
    // one (Enter / ✓) works for every hotcue.
    if (unchecked && markerKindOf(pCue->getLabel()) != MarkerKind::None) {
        return false;
    }
    const QString label = pCue->getLabel();
    const QString wanted = unchecked ? uncheckedLabel(label) : withoutUncheckedMark(label);
    if (wanted == label) {
        return false;
    }
    pCue->setLabel(wanted);
    return true;
}

QColor fadedColor(const QColor& color, float keep, const QColor& base) {
    if (!color.isValid()) {
        return color;
    }
    // Part way to the dark background: clearly "not done yet", still
    // recognisable as its colour.
    return QColor::fromRgbF(
            static_cast<float>(base.redF() * (1 - keep) + color.redF() * keep),
            static_cast<float>(base.greenF() * (1 - keep) + color.greenF() * keep),
            static_cast<float>(base.blueF() * (1 - keep) + color.blueF() * keep));
}

QColor displayColor(const Cue& cue) {
    const QColor color = mixxx::RgbColor::toQColor(cue.getColor());
    return isUnchecked(cue) ? fadedColor(color) : color;
}

QString autoMarkerLabel(MarkerKind kind, const QString& detail) {
    return uncheckedLabel(markedLabel(kind, detail.trimmed()));
}

MarkerKind autoMarkerKindOf(const QString& boxKind) {
    if (boxKind == QLatin1String("tempo")) {
        return MarkerKind::TempoChange;
    }
    if (boxKind == QLatin1String("key")) {
        return MarkerKind::KeyChange;
    }
    if (boxKind == QLatin1String("chorus")) {
        return MarkerKind::Chorus;
    }
    return MarkerKind::None;
}

namespace {

/// CP233: this chorus was placed before, maybe a beat or two away.
bool wasChorusPlaced(double seconds, const QSet<QString>& placedKeys) {
    const QString prefix = QStringLiteral("chorus:");
    return std::any_of(placedKeys.cbegin(), placedKeys.cend(), [&](const QString& key) {
        bool ok = false;
        const double placedAt = QStringView(key).mid(prefix.size()).toDouble(&ok);
        return key.startsWith(prefix) && ok &&
                std::abs(placedAt - seconds) <= kSameChorusSeconds;
    });
}

} // namespace

QString autoMarkerKey(const AutoMarkerSuggestion& suggestion) {
    const QString kind = suggestion.kind == MarkerKind::KeyChange ? QStringLiteral("key")
            : suggestion.kind == MarkerKind::Chorus               ? QStringLiteral("chorus")
                                                                  : QStringLiteral("tempo");
    return kind + QLatin1Char(':') +
            QString::number(static_cast<long long>(std::llround(suggestion.seconds)));
}

AutoMarkerPlan planAutoMarkers(const QList<AutoMarkerSuggestion>& suggestions,
        const QList<ExistingHotcue>& existing,
        const QSet<QString>& placedKeys,
        const std::function<double(double)>& snap,
        int firstSlot,
        int slotCount,
        int fallbackSlot) {
    AutoMarkerPlan plan;
    QSet<int> taken;
    QList<ExistingHotcue> markers = existing;
    for (const ExistingHotcue& cue : existing) {
        taken.insert(cue.slot);
    }
    QList<AutoMarkerSuggestion> sorted = suggestions;
    std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) {
        return a.seconds < b.seconds;
    });
    for (const AutoMarkerSuggestion& suggestion : std::as_const(sorted)) {
        const bool chorus = suggestion.kind == MarkerKind::Chorus;
        if (!chorus && suggestion.kind != MarkerKind::TempoChange &&
                suggestion.kind != MarkerKind::KeyChange) {
            continue;
        }
        if (placedKeys.contains(autoMarkerKey(suggestion)) ||
                (chorus && wasChorusPlaced(suggestion.seconds, placedKeys))) {
            ++plan.alreadyPlaced;
            continue;
        }
        const double seconds = snap ? snap(suggestion.seconds) : suggestion.seconds;
        const bool nearExisting = std::any_of(markers.cbegin(),
                markers.cend(),
                [&](const ExistingHotcue& cue) {
                    return (cue.kind == suggestion.kind || (chorus && cue.chorus)) &&
                            std::abs(cue.seconds - seconds) <= kAutoMarkerNearSeconds;
                });
        if (nearExisting) {
            ++plan.alreadyMarked;
            continue;
        }
        const int endSlot = chorus ? std::max(slotCount, kMaxNumberOfHotcues) : slotCount;
        int slot = firstSlot;
        while (slot < endSlot && taken.contains(slot)) {
            ++slot;
        }
        if (slot >= endSlot && chorus) {
            ++plan.noFreePad;
            continue;
        }
        if (slot >= endSlot) {
            // 9–16 full: the free pads 5–8, never an existing cue.
            slot = fallbackSlot;
            while (slot < firstSlot && taken.contains(slot)) {
                ++slot;
            }
            if (slot >= firstSlot) {
                ++plan.noFreePad;
                continue;
            }
            ++plan.fallback;
        }
        taken.insert(slot);
        markers.append(ExistingHotcue{slot, suggestion.kind, seconds});
        plan.placements.append(AutoMarkerPlacement{
                slot, seconds, autoMarkerLabel(suggestion.kind, suggestion.detail), suggestion});
    }
    return plan;
}

int firstFreeSlot(const QList<QSet<int>>& taken, int firstSlot, int slotCount) {
    for (int slot = firstSlot; slot < slotCount; ++slot) {
        if (std::none_of(taken.cbegin(), taken.cend(), [slot](const QSet<int>& set) {
                return set.contains(slot);
            })) {
            return slot;
        }
    }
    return -1;
}

bool isPlacedAutoMarker(MarkerKind kind, double seconds, const QSet<QString>& placedKeys) {
    if (kind != MarkerKind::TempoChange && kind != MarkerKind::KeyChange) {
        return false;
    }
    const QString prefix = kind == MarkerKind::KeyChange ? QStringLiteral("key:")
                                                         : QStringLiteral("tempo:");
    return std::any_of(placedKeys.cbegin(), placedKeys.cend(), [&](const QString& key) {
        bool ok = false;
        const double placedAt = QStringView(key).mid(prefix.size()).toDouble(&ok);
        return key.startsWith(prefix) && ok && std::abs(placedAt - seconds) <= 3.0;
    });
}

QList<AutoMarkerSuggestion> parseTempoPoints(const QString& points) {
    QList<AutoMarkerSuggestion> result;
    const QStringList parts = points.split(QLatin1Char(';'), Qt::SkipEmptyParts);
    for (const QString& part : parts) {
        const int colon = part.indexOf(QLatin1Char(':'));
        if (colon <= 0) {
            continue;
        }
        bool ok = false;
        const double seconds = part.left(colon).trimmed().toDouble(&ok);
        if (!ok || seconds < 0) {
            continue;
        }
        result.append(AutoMarkerSuggestion{
                MarkerKind::TempoChange, seconds, part.mid(colon + 1).trimmed()});
    }
    return result;
}

CueConversion planCueConversion(mixxx::CueType type,
        mixxx::RgbColor color,
        const QString& label,
        bool keyChangeLabels) {
    if (type != mixxx::CueType::HotCue || markerKindOf(label) != MarkerKind::None ||
            label.startsWith(kUncheckedMark)) {
        return CueConversion::Nothing;
    }
    if (keyChangeLabels &&
            label.trimmed().compare(QLatin1String("keychange"), Qt::CaseInsensitive) == 0) {
        return CueConversion::ToKeyChange;
    }
    if (color == kOneColor) {
        return CueConversion::ToOne;
    }
    if (color == kOldYellowColor) {
        return CueConversion::ToChecked;
    }
    if (color == kNoTypeColor) {
        // N3 (Andy): his own cues are checked — orange stays full.
        return CueConversion::Nothing;
    }
    return CueConversion::LeftAlone;
}

bool applyCueConversion(Cue* pCue, CueConversion conversion) {
    if (!pCue) {
        return false;
    }
    // Re-plan against the live cue: it may have changed since the preview.
    if (planCueConversion(pCue->getType(),
                pCue->getColor(),
                pCue->getLabel(),
                conversion == CueConversion::ToKeyChange) != conversion) {
        return false;
    }
    switch (conversion) {
    case CueConversion::ToOne:
        return setMarker(pCue, MarkerKind::One, kNoTypeColor);
    case CueConversion::ToKeyChange:
        // "keychange" becomes the symbol, not a label next to it.
        pCue->setLabel(QString());
        return setMarker(pCue, MarkerKind::KeyChange, kNoTypeColor);
    case CueConversion::ToChecked:
        pCue->setColor(kNoTypeColor);
        return true;
    case CueConversion::Nothing:
    case CueConversion::LeftAlone:
        break;
    }
    return false;
}

TypeKeyResult applyTypeKey(Cue* pCue,
        int qtKey,
        mixxx::RgbColor unflaggedColor,
        bool replaceTypes) {
    if (!pCue) {
        return TypeKeyResult::NotHandled;
    }
    const bool enter = qtKey == Qt::Key_Return || qtKey == Qt::Key_Enter;
    if (pCue->getType() == mixxx::CueType::Loop) {
        if (!enter) {
            return TypeKeyResult::NotHandled;
        }
        pCue->setColor(kSafeLoopColor);
        return TypeKeyResult::SafeLoop;
    }
    if (pCue->getType() != mixxx::CueType::HotCue) {
        return TypeKeyResult::NotHandled;
    }
    if (enter) {
        setUnchecked(pCue, false);
        return TypeKeyResult::Checked;
    }
    const MarkerKind kind = markerKindForKey(qtKey);
    if (kind == MarkerKind::None) {
        return TypeKeyResult::NotHandled;
    }
    if (replaceTypes && kind != MarkerKind::NoPhrase) {
        // IDEA-39: the pad's automatic type is only a guess - the typed one wins.
        // ⊘ is no type: it switches the pad type's phrase role off instead.
        setMarker(pCue, kind, unflaggedColor);
        return TypeKeyResult::Typed;
    }
    // N4 (Andy): each letter adds its type; a set one is removed.
    const bool had = hasMarkerKind(pCue->getLabel(), kind);
    toggleMarker(pCue, kind, unflaggedColor);
    return had ? TypeKeyResult::Removed : TypeKeyResult::Typed;
}

audio::FramePos loopEntryPosition(const Cue& loop, const QList<CuePointer>& cues) {
    const Cue::StartAndEndPositions range = loop.getStartAndEndPosition();
    if (loop.getType() != mixxx::CueType::Loop || !range.startPosition.isValid() ||
            !range.endPosition.isValid()) {
        return range.startPosition;
    }
    // M1 (Andy 2026-12-09): a phrase-level marker (ONE / chorus / start) beats a
    // plain downbeat; the earliest of the strongest level inside wins.
    std::optional<audio::FramePos> firstPhrase;
    std::optional<audio::FramePos> firstDownbeat;
    for (const CuePointer& pCue : cues) {
        if (!pCue || pCue->getType() != mixxx::CueType::HotCue) {
            continue;
        }
        const QString label = pCue->getLabel();
        if (label.startsWith(kUncheckedMark)) {
            // IDEA-43 / CP216: an unchecked marker (the auto start marker) is no ONE.
            continue;
        }
        const bool phrase = marksPhrase(label);
        if (!phrase && !marksOne(label)) {
            continue;
        }
        const audio::FramePos position = pCue->getPosition();
        if (!position.isValid() || position < range.startPosition ||
                position >= range.endPosition) {
            continue;
        }
        auto& first = phrase ? firstPhrase : firstDownbeat;
        if (!first || position < *first) {
            first = position;
        }
    }
    if (firstPhrase) {
        return *firstPhrase;
    }
    return firstDownbeat.value_or(range.startPosition);
}

bool hasNoOnesTag(const QString& comment) {
    static const QString kBeatWaltz = QString::fromUtf8("\xF0\x9F\xA6\x9E" "beatWaltz");
    const QStringList tokens = comment.split(QLatin1Char(','));
    for (const QString& raw : tokens) {
        const QString token = raw.trimmed();
        if (token.compare(QLatin1String("Waltz"), Qt::CaseInsensitive) == 0 ||
                token.compare(QLatin1String("Waltzy"), Qt::CaseInsensitive) == 0 ||
                token.compare(kBeatWaltz, Qt::CaseInsensitive) == 0) {
            return true;
        }
    }
    return false;
}

Resolved resolve(const Row* pRow,
        const QList<CuePointer>& cues,
        const QString& comment,
        const BeatsPointer& pBeats) {
    Resolved result;
    if (pRow) {
        result.mode = pRow->mode;
    } else if (hasNoOnesTag(comment)) {
        result.mode = Mode::NoOnes;
        result.modeFromTag = true;
    }
    if (result.mode == Mode::NoOnes || !pBeats) {
        result.source = Source::None;
        return result;
    }

    // Explicit: table ONEs (not soft) + ONE-marker hotcues.
    if (pRow && !pRow->onesSoft) {
        for (double frame : pRow->ones) {
            result.ones.append(audio::FramePos(frame));
        }
    }
    std::optional<audio::FramePos> hotcue1;
    for (const CuePointer& pCue : cues) {
        if (!pCue) {
            continue;
        }
        const audio::FramePos position = pCue->getPosition();
        if (!position.isValid()) {
            continue;
        }
        if (pCue->getType() == mixxx::CueType::HotCue &&
                pCue->getLabel().startsWith(kUncheckedMark)) {
            // IDEA-43 (Andy 2026-12-16): an unchecked marker (the auto start
            // marker "◌ Ⓢ" on hotcue 1) never sets a ONE - not as a marker,
            // not as the hotcue-1 default.
            continue;
        }
        if (pCue->getType() == mixxx::CueType::HotCue && marksOne(pCue->getLabel())) {
            // CP190: ❶ = a bar ONE; Ⓟ Ⓒ Ⓢ = a phrase ONE (and a bar ONE).
            result.ones.append(position);
            if (marksPhrase(pCue->getLabel())) {
                result.phraseOnes.append(position);
            }
        } else if (pCue->getHotCue() == mixxx::kFirstHotCueIndex && !isFlaggedCue(*pCue)) {
            hotcue1 = position;
        }
    }
    if (!result.ones.isEmpty()) {
        result.source = Source::Explicit;
        return result;
    }
    if (hotcue1) {
        result.ones.append(*hotcue1);
        result.source = Source::Hotcue1;
        return result;
    }
    if (pRow && pRow->onesSoft && !pRow->ones.isEmpty()) {
        for (double frame : pRow->ones) {
            result.ones.append(audio::FramePos(frame));
        }
        result.source = Source::Soft;
        return result;
    }
    result.ones.append(*pBeats->cfirstmarker());
    result.source = Source::FirstBeat;
    return result;
}

long long beatIndexOf(const Beats& beats, audio::FramePos position) {
    const audio::FramePos closest = beats.findClosestBeat(position);
    if (!closest.isValid()) {
        return 0;
    }
    const auto it = beats.iteratorFrom(closest - kHalfFrame);
    return static_cast<long long>(it - beats.cfirstmarker());
}

OnePositions onePositions(const Beats& beats,
        const BarCounter& counter,
        audio::FramePos endPosition) {
    OnePositions positions;
    if (counter.isEmpty() || !endPosition.isValid()) {
        return positions;
    }
    // A song has a few hundred beats; the cap only guards a broken grid.
    constexpr int kMaxBeats = 100000;
    auto it = beats.iteratorFrom(audio::FramePos(0));
    long long index = it - beats.cfirstmarker();
    for (int n = 0; n < kMaxBeats && it != beats.cend() && *it <= endPosition;
            ++n, ++it, ++index) {
        const BarCounter::Pos pos = counter.at(index);
        if (pos.isPhraseOne()) {
            positions.phrases.push_back((*it).value());
        } else if (pos.isOne()) {
            positions.bars.push_back((*it).value());
        }
    }
    return positions;
}

BarCounter::BarCounter(std::vector<long long> oneBeatIndices,
        std::vector<long long> phraseBeatIndices)
        : m_ones(std::move(oneBeatIndices)),
          m_phrases(std::move(phraseBeatIndices)) {
    m_ones.insert(m_ones.end(), m_phrases.begin(), m_phrases.end());
    std::sort(m_ones.begin(), m_ones.end());
    m_ones.erase(std::unique(m_ones.begin(), m_ones.end()), m_ones.end());
    std::sort(m_phrases.begin(), m_phrases.end());
    m_phrases.erase(std::unique(m_phrases.begin(), m_phrases.end()), m_phrases.end());
    m_ordinals.reserve(m_ones.size());
    for (size_t i = 0; i < m_ones.size(); ++i) {
        if (i == 0) {
            m_ordinals.push_back(0);
            continue;
        }
        // Bars from the previous ONE up to this one; a shortened last bar
        // (this ONE restarts the count) still counts as a bar.
        const long long distance = m_ones[i] - m_ones[i - 1];
        m_ordinals.push_back(m_ordinals.back() + (distance + kBeatsPerBar - 1) / kBeatsPerBar);
    }
    m_phraseOrdinals.reserve(m_phrases.size());
    for (long long phrase : m_phrases) {
        const auto it = std::lower_bound(m_ones.begin(), m_ones.end(), phrase);
        m_phraseOrdinals.push_back(m_ordinals[it - m_ones.begin()]);
    }
}

BarCounter BarCounter::fromResolved(const Beats& beats, const Resolved& resolved) {
    if (resolved.mode == Mode::NoOnes) {
        return BarCounter();
    }
    std::vector<long long> indices;
    indices.reserve(resolved.ones.size());
    for (const audio::FramePos& one : resolved.ones) {
        indices.push_back(beatIndexOf(beats, one));
    }
    std::vector<long long> phrases;
    phrases.reserve(resolved.phraseOnes.size());
    for (const audio::FramePos& one : resolved.phraseOnes) {
        phrases.push_back(beatIndexOf(beats, one));
    }
    return BarCounter(std::move(indices), std::move(phrases));
}

long long BarCounter::barOrdinal(long long beatIndex, Pos* pPos) const {
    // Governing ONE = the last ONE at or before beatIndex.
    auto it = std::upper_bound(m_ones.begin(), m_ones.end(), beatIndex);
    if (it == m_ones.begin()) {
        // Before the first ONE: count backwards from it.
        const long long offset = beatIndex - m_ones.front(); // < 0
        pPos->bar = floorDiv(offset, kBeatsPerBar);
        pPos->beatInBar = static_cast<int>(offset - pPos->bar * kBeatsPerBar);
        return pPos->bar;
    }
    --it;
    const long long offset = beatIndex - *it; // >= 0
    pPos->bar = offset / kBeatsPerBar;
    pPos->beatInBar = static_cast<int>(offset % kBeatsPerBar);
    return m_ordinals[it - m_ones.begin()] + pPos->bar;
}

BarCounter::Pos BarCounter::at(long long beatIndex) const {
    Pos pos;
    if (m_ones.empty()) {
        return pos;
    }
    const long long ordinal = barOrdinal(beatIndex, &pos);
    // Phrase anchor: the last phrase marker at or before the beat (before the
    // first one: the first one, counted backwards); none = the first ONE.
    long long anchor = 0;
    if (!m_phrases.empty()) {
        auto it = std::upper_bound(m_phrases.begin(), m_phrases.end(), beatIndex);
        if (it != m_phrases.begin()) {
            --it;
        }
        anchor = m_phraseOrdinals[it - m_phrases.begin()];
    }
    const long long inPhrase = ordinal - anchor;
    pos.barInPhrase = static_cast<int>(
            inPhrase - floorDiv(inPhrase, kBarsPerPhrase) * kBarsPerPhrase);
    return pos;
}

bool BarCounter::isIrregular() const {
    for (size_t i = 1; i < m_ones.size(); ++i) {
        if ((m_ones[i] - m_ones[i - 1]) % kBeatsPerBar != 0) {
            return true;
        }
    }
    return false;
}

bool BarCounter::isPhraseIrregular() const {
    if (isIrregular()) {
        return true;
    }
    for (size_t i = 1; i < m_phraseOrdinals.size(); ++i) {
        if ((m_phraseOrdinals[i] - m_phraseOrdinals[i - 1]) % kBarsPerPhrase != 0) {
            return true;
        }
    }
    return false;
}

bool BarCounter::restartsCount(long long beatIndex) const {
    const auto it = std::lower_bound(m_ones.begin(), m_ones.end(), beatIndex);
    if (it == m_ones.end() || *it != beatIndex || it == m_ones.begin()) {
        return false;
    }
    return (beatIndex - *(it - 1)) % kBeatsPerBar != 0;
}

bool BarCounter::breaksPhrase(long long beatIndex) const {
    const auto it = std::lower_bound(m_phrases.begin(), m_phrases.end(), beatIndex);
    if (it == m_phrases.end() || *it != beatIndex || it == m_phrases.begin()) {
        return false;
    }
    if (restartsCount(beatIndex)) {
        return true;
    }
    const size_t i = it - m_phrases.begin();
    return (m_phraseOrdinals[i] - m_phraseOrdinals[i - 1]) % kBarsPerPhrase != 0;
}

int applyOneMarkerColours(const QList<CuePointer>& cues,
        const Beats& beats,
        const BarCounter& counter,
        const std::function<mixxx::RgbColor(int hotcueIndex)>& normalColor) {
    int changed = 0;
    for (const CuePointer& pCue : cues) {
        if (!pCue || pCue->getType() != mixxx::CueType::HotCue) {
            continue;
        }
        // The strongest type decides (CP190): ⚠/🔑/⏱ are left alone. Energy
        // markers (2026-12-09): drop / voice / up / down count as phrase ONEs
        // too (unless ⊘), so they turn red off the phrase like a chorus.
        const QString label = pCue->getLabel();
        const MarkerKind primary = markerKindOf(label);
        // IDEA-43: an unchecked marker is no ONE, so it is never off the count.
        if (!isOneKind(primary) || !marksOne(label) || label.startsWith(kUncheckedMark)) {
            continue;
        }
        const audio::FramePos position = pCue->getPosition();
        if (!position.isValid()) {
            continue;
        }
        const long long index = beatIndexOf(beats, position);
        const bool red = marksPhrase(label) ? counter.breaksPhrase(index)
                                            : counter.restartsCount(index);
        const mixxx::RgbColor color = pCue->getColor();
        mixxx::RgbColor wanted = color;
        if (red) {
            wanted = kMarkerColor;
        } else if (color == kMarkerColor) {
            wanted = primary == MarkerKind::One ? normalColor(pCue->getHotCue())
                                                : *markerColor(primary);
        }
        if (wanted != color) {
            pCue->setColor(wanted);
            ++changed;
        }
    }
    return changed;
}

std::optional<Row> rowAfterCueSet(const Row* pRow,
        const Resolved& resolved,
        audio::FramePos position) {
    if (resolved.mode != Mode::Bars || resolved.source != Source::FirstBeat ||
            !position.isValid()) {
        return std::nullopt;
    }
    Row row = pRow ? *pRow : Row();
    row.mode = Mode::Bars;
    row.ones = {position.value()};
    row.onesSoft = true;
    return row;
}

std::optional<Row> rowWithSoftOne(const Row* pRow, audio::FramePos position) {
    if (!position.isValid() || (pRow && !pRow->onesSoft && !pRow->ones.isEmpty())) {
        return std::nullopt;
    }
    Row row = pRow ? *pRow : Row();
    if (row.onesSoft && row.ones == QList<double>{position.value()}) {
        return std::nullopt;
    }
    row.ones = {position.value()};
    row.onesSoft = true;
    return row;
}

std::optional<Row> rowAfterGridAligned(const Row* pRow,
        const Resolved& resolved,
        audio::FramePos position) {
    if (resolved.mode != Mode::Bars || resolved.source == Source::Explicit ||
            !position.isValid()) {
        return std::nullopt;
    }
    Row row = pRow ? *pRow : Row();
    row.mode = Mode::Bars;
    row.ones = {position.value()};
    row.onesSoft = false;
    return row;
}

Row rowWithOneSet(const Row* pRow,
        const Resolved& resolved,
        const Beats& beats,
        audio::FramePos position) {
    Row row = pRow ? *pRow : Row();
    QList<double> ones;
    if (pRow && !pRow->onesSoft) {
        ones = pRow->ones;
    }
    // Keep an assumed ONE he set himself (hotcue 1 / first cue) as explicit too.
    if (resolved.mode == Mode::Bars &&
            (resolved.source == Source::Hotcue1 || resolved.source == Source::Soft)) {
        for (const audio::FramePos& one : resolved.ones) {
            ones.append(one.value());
        }
    }
    const audio::FramePos snapped = beats.findClosestBeat(position);
    ones.append(snapped.isValid() ? snapped.value() : position.value());

    // One ONE per beat.
    QList<double> unique;
    std::vector<long long> seen;
    for (double frame : std::as_const(ones)) {
        const long long index = beatIndexOf(beats, audio::FramePos(frame));
        if (std::find(seen.begin(), seen.end(), index) != seen.end()) {
            continue;
        }
        seen.push_back(index);
        unique.append(frame);
    }
    std::sort(unique.begin(), unique.end());
    row.ones = unique;
    row.onesSoft = false;
    row.mode = Mode::Bars;
    return row;
}

std::optional<Row> rowWithOneRemoved(const Row* pRow,
        const Beats& beats,
        audio::FramePos position) {
    if (!pRow || pRow->onesSoft || pRow->ones.isEmpty()) {
        return std::nullopt;
    }
    const long long target = beatIndexOf(beats, position);
    Row row = *pRow;
    row.ones.clear();
    for (double frame : pRow->ones) {
        if (beatIndexOf(beats, audio::FramePos(frame)) != target) {
            row.ones.append(frame);
        }
    }
    if (row.ones.size() == pRow->ones.size()) {
        return std::nullopt;
    }
    return row;
}

bool isOneAt(const Beats& beats, const BarCounter& counter, audio::FramePos position) {
    if (counter.isEmpty() || !position.isValid()) {
        return false;
    }
    return counter.at(beatIndexOf(beats, position)).isOne();
}

Row rowWithMode(const Row* pRow, Mode mode) {
    Row row = pRow ? *pRow : Row();
    row.mode = mode;
    return row;
}

namespace {
const QString kIrregularSuffix = QStringLiteral("|irregular");
} // namespace

std::optional<Row> rowApproved(const Row* pRow,
        const Resolved& resolved,
        const QString& sig,
        bool irregular) {
    if (sig.isEmpty()) {
        return std::nullopt;
    }
    Row row = pRow ? *pRow : Row();
    row.mode = resolved.mode;
    row.approved = true;
    row.gridSig = irregular ? sig + kIrregularSuffix : sig;
    return row;
}

QString sigBase(const QString& storedSig) {
    return storedSig.endsWith(kIrregularSuffix)
            ? storedSig.left(storedSig.size() - kIrregularSuffix.size())
            : storedSig;
}

bool sigIrregular(const QString& storedSig) {
    return storedSig.endsWith(kIrregularSuffix);
}

std::optional<Row> rowApprovalRemoved(const Row* pRow) {
    if (!pRow || !pRow->approved) {
        return std::nullopt;
    }
    Row row = *pRow;
    row.approved = false;
    return row;
}

QString fingerprint(const Beats& beats, const Resolved& resolved, const BarCounter& counter) {
    QByteArray data;
    data.reserve(64 + 24 * static_cast<int>(beats.getMarkers().size()));
    for (const BeatMarker& marker : beats.getMarkers()) {
        data += QByteArray::number(marker.position().value(), 'f', 3);
        data += ':';
        data += QByteArray::number(marker.beatsTillNextMarker());
        data += ';';
    }
    data += "L";
    data += QByteArray::number(beats.getLastMarkerPosition().value(), 'f', 3);
    data += '@';
    data += QByteArray::number(beats.getLastMarkerBpm().value(), 'f', 6);
    data += "|M";
    data += QByteArray::number(static_cast<int>(resolved.mode));
    data += "|O";
    for (long long one : counter.ones()) {
        data += QByteArray::number(one);
        data += ',';
    }
    return QString::fromLatin1(
            QCryptographicHash::hash(data, QCryptographicHash::Sha1).toHex());
}

// ---- step 5 (IDEA-32): warnings + tints.

namespace {

/// Token (trimmed, optional 🦞 in front) = `stem` + only +, -, ±, !, digits, spaces.
bool hasChangeToken(const QString& comment, QLatin1String stem) {
    static const QString kLobster = QString::fromUtf8("\xF0\x9F\xA6\x9E");
    static const QString kPlusMinus = QString::fromUtf8("\xC2\xB1");
    const QStringList tokens = comment.split(QLatin1Char(','));
    for (const QString& raw : tokens) {
        QString token = raw.trimmed();
        if (token.startsWith(kLobster)) {
            token = token.mid(kLobster.size()).trimmed();
        }
        if (!token.startsWith(stem, Qt::CaseInsensitive)) {
            continue;
        }
        bool ok = true;
        const auto rest = token.mid(stem.size());
        for (const QChar c : rest) {
            if (!(c.isDigit() || c == QLatin1Char('+') || c == QLatin1Char('-') ||
                        c == QLatin1Char('!') || c == QLatin1Char(' ') ||
                        c == kPlusMinus.at(0))) {
                ok = false;
                break;
            }
        }
        if (ok) {
            return true;
        }
    }
    return false;
}

QString timeText(double seconds) {
    const int total = static_cast<int>(seconds + 0.5);
    return QStringLiteral("%1:%2").arg(total / 60).arg(total % 60, 2, 10, QLatin1Char('0'));
}

QString positionsText(QList<double> seconds) {
    std::sort(seconds.begin(), seconds.end());
    QStringList parts;
    for (double s : std::as_const(seconds)) {
        parts.append(timeText(s));
    }
    return parts.join(QStringLiteral(", "));
}

} // namespace

bool hasKeyChangeTag(const QString& comment) {
    return hasChangeToken(comment, QLatin1String("keychange"));
}

bool hasTempoChangeTag(const QString& comment) {
    return hasChangeToken(comment, QLatin1String("tempochange"));
}

bool parsePlaylistRule(const QString& argument, PlaylistRule* pRule) {
    const QString arg = argument.trimmed().toLower();
    if (arg == QLatin1String("keytodo") || arg == QLatin1String("keynomarker")) {
        *pRule = PlaylistRule::KeyChangeNoMarker;
    } else if (arg == QLatin1String("keymarker") || arg == QLatin1String("keychange")) {
        *pRule = PlaylistRule::KeyChangeMarker;
    } else if (arg == QLatin1String("tempotodo") || arg == QLatin1String("temponomarker")) {
        *pRule = PlaylistRule::TempoChangeNoMarker;
    } else if (arg == QLatin1String("tempomarker") || arg == QLatin1String("tempochange")) {
        *pRule = PlaylistRule::TempoChangeMarker;
    } else if (arg == QLatin1String("approved") || arg == QLatin1String("ones")) {
        *pRule = PlaylistRule::ApprovedOnes;
    } else {
        return false;
    }
    return true;
}

bool matchesPlaylistRule(PlaylistRule rule, const Warnings& warnings, bool withOnes) {
    switch (rule) {
    case PlaylistRule::KeyChangeNoMarker:
        return warnings.keyChangeTag && warnings.keyChangeSeconds.isEmpty();
    case PlaylistRule::KeyChangeMarker:
        return !warnings.keyChangeSeconds.isEmpty();
    case PlaylistRule::TempoChangeNoMarker:
        return warnings.tempoChangeTag && warnings.tempoChangeSeconds.isEmpty();
    case PlaylistRule::TempoChangeMarker:
        return !warnings.tempoChangeSeconds.isEmpty();
    case PlaylistRule::ApprovedOnes:
        return warnings.gridApproved && withOnes;
    }
    return false;
}

Tint bpmTint(const Warnings& warnings) {
    if (warnings.tempoChange()) {
        return Tint::Warning;
    }
    if (warnings.gridApproved) {
        return warnings.irregular ? Tint::Irregular : Tint::Approved;
    }
    return Tint::None;
}

Tint keyTint(const Warnings& warnings) {
    return warnings.keyChange() ? Tint::Warning : Tint::None;
}

QColor tintColor(Tint tint) {
    switch (tint) {
    case Tint::Warning:
        return QColor(150, 30, 30, 150); // dark muted red
    case Tint::Irregular:
        return QColor(230, 130, 30, 95); // slight orange
    case Tint::Approved:
        return QColor(60, 120, 210, 85); // slight blue
    case Tint::None:
        break;
    }
    return QColor();
}

QString bpmTooltip(const Warnings& warnings) {
    QStringList lines;
    if (warnings.tempoChange()) {
        lines.append(QObject::tr("Tempo change"));
        if (warnings.tempoChangeTag) {
            lines.append(QObject::tr("- tagged (tempochange)"));
        }
        if (!warnings.tempoChangeSeconds.isEmpty()) {
            lines.append(QObject::tr("- marker at %1").arg(positionsText(warnings.tempoChangeSeconds)));
        } else {
            lines.append(QObject::tr("- no tempo-change marker yet"));
        }
    }
    if (warnings.gridApproved) {
        lines.append(warnings.irregular
                        ? QObject::tr("Grid approved - irregular downbeats (bars not all 4 beats)")
                        : QObject::tr("Grid approved (BPM + grid + downbeats)"));
    }
    return lines.join(QLatin1Char('\n'));
}

QString keyTooltip(const Warnings& warnings) {
    if (!warnings.keyChange()) {
        return QString();
    }
    QStringList lines{QObject::tr("Key change")};
    if (warnings.keyChangeTag) {
        lines.append(QObject::tr("- tagged (keychange)"));
    }
    if (!warnings.keyChangeSeconds.isEmpty()) {
        lines.append(QObject::tr("- marker at %1").arg(positionsText(warnings.keyChangeSeconds)));
    } else {
        lines.append(QObject::tr("- no key-change marker yet"));
    }
    return lines.join(QLatin1Char('\n'));
}

void addMarkerWarnings(Warnings* pWarnings, const QList<CuePointer>& cues, double sampleRate) {
    for (const CuePointer& pCue : cues) {
        if (!pCue || pCue->getType() != mixxx::CueType::HotCue) {
            continue;
        }
        const audio::FramePos position = pCue->getPosition();
        const double seconds = (position.isValid() && sampleRate > 0)
                ? position.value() / sampleRate
                : 0.0;
        // AUTO MARKERS (Andy): an unchecked auto marker is
        // still "to do" — only a checked one counts as a marker.
        if (isUnchecked(*pCue)) {
            continue;
        }
        const QList<MarkerKind> kinds = markerKindsOf(pCue->getLabel());
        if (kinds.contains(MarkerKind::KeyChange)) {
            pWarnings->keyChangeSeconds.append(seconds);
        }
        if (kinds.contains(MarkerKind::TempoChange)) {
            pWarnings->tempoChangeSeconds.append(seconds);
        }
    }
}

} // namespace mixxx::bargrid
