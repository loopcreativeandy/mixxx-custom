#include "library/chorusslots.h"

#include <algorithm>

#include "library/stemoriginal.h"
#include "track/bargrid.h"
#include "track/track.h"
#include "util/defs.h"

namespace mixxx::chorusslots {

namespace bg = mixxx::bargrid;

Plan plan(const QList<QPair<int, QString>>& hotcues,
        const QSet<int>& taken,
        const QSet<int>& alsoTaken) {
    QList<int> chorusSlots;
    for (const auto& [slot, label] : hotcues) {
        if (slot >= kLowFirstSlot && slot < kLowEndSlot &&
                bg::hasMarkerKind(label, bg::MarkerKind::Chorus)) {
            chorusSlots.append(slot);
        }
    }
    std::sort(chorusSlots.begin(), chorusSlots.end());
    QSet<int> used = taken;
    Plan result;
    for (const int from : std::as_const(chorusSlots)) {
        const int to = bg::firstFreeSlot({used, alsoTaken}, kFirstSlot, kMaxNumberOfHotcues);
        if (to < 0) {
            ++result.stuck;
            continue;
        }
        used.insert(to);
        result.moves.append(Move{from, to});
    }
    return result;
}

namespace {

Plan planFor(const Track& track, const QSet<int>& alsoTaken) {
    QList<QPair<int, QString>> hotcues;
    QSet<int> taken;
    const auto cues = track.getCuePoints();
    for (const CuePointer& pCue : cues) {
        if (!pCue || pCue->getHotCue() < 0) {
            continue;
        }
        taken.insert(pCue->getHotCue());
        if (pCue->getType() == mixxx::CueType::HotCue) {
            hotcues.append({pCue->getHotCue(), pCue->getLabel()});
        }
    }
    return plan(hotcues, taken, alsoTaken);
}

} // namespace

Plan planForTrack(const Track& track, const QSet<int>& alsoTaken) {
    return planFor(track, alsoTaken);
}

Plan applyToTrack(Track& track, const QSet<int>& alsoTaken) {
    Plan result = planFor(track, alsoTaken);
    QList<Move> done;
    for (const Move& move : std::as_const(result.moves)) {
        if (mixxx::stemoriginal::moveHotcueSlot(track, move.from, move.to)) {
            done.append(move);
        } else {
            ++result.stuck; // cannot happen with a fresh plan
        }
    }
    result.moves = done;
    return result;
}

} // namespace mixxx::chorusslots
