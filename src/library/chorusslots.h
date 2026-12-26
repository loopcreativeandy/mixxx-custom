#pragma once

#include <QList>
#include <QPair>
#include <QSet>
#include <QString>

#include "track/track_decl.h"

/// andy-custom IDEA-44 (Andy 2026-12-21): chorus markers live on pads 9 and up,
/// pads 2–8 stay free for loops.
///
/// A plain hotcue on pads 2–8 that carries the chorus type (Ⓒ, checked or
/// not, also together with other types) moves to the first free pad from 9 up
/// - past 16 when 9–16 are full (Mixxx has 36). Everything else stays where it
/// is: pad 1, plain hotcues, loops, the other marker types.
namespace mixxx::chorusslots {

/// Pads 2–8 (0-based 1..7) are the ones chorus markers leave.
constexpr int kLowFirstSlot = 1;
constexpr int kLowEndSlot = 8;
/// Pad 9 (0-based 8) is the first pad a chorus marker may go to.
constexpr int kFirstSlot = 8;

struct Move {
    int from = -1; ///< 0-based hotcue slot (1..7)
    int to = -1;   ///< 0-based hotcue slot (>= 8)
    friend bool operator==(const Move& a, const Move& b) {
        return a.from == b.from && a.to == b.to;
    }
};

} // namespace mixxx::chorusslots

// Not Q_PRIMITIVE_TYPE: a default Move is {-1, -1}, not all zero.
Q_DECLARE_TYPEINFO(mixxx::chorusslots::Move, Q_RELOCATABLE_TYPE);

namespace mixxx::chorusslots {

struct Plan {
    QList<Move> moves;
    int stuck = 0; ///< chorus markers with no free pad from 9 up (all 36 taken)
};

/// Pure planner. `hotcues` = (0-based slot, label) of the PLAIN hotcues (no
/// loops); `taken` = every slot in use on the file; `alsoTaken` = the slots of
/// the other file of a stem pair, so both files get the same pad. Lower pads
/// move first (pad 4 before pad 6).
Plan plan(const QList<QPair<int, QString>>& hotcues,
        const QSet<int>& taken,
        const QSet<int>& alsoTaken = {});

/// What applyToTrack() would do, without changing anything.
Plan planForTrack(const Track& track, const QSet<int>& alsoTaken = {});
/// Moves the track's chorus markers from pads 2–8 to 9+. Through the Track
/// object: a loaded deck sees it at once, Mixxx saves the cues the normal way.
/// Position, type, colour and label stay (so the ONE / bar grid is unchanged).
Plan applyToTrack(Track& track, const QSet<int>& alsoTaken = {});

} // namespace mixxx::chorusslots
