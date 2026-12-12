#pragma once

#include <QHash>
#include <QList>
#include <QtGlobal>

// IDEA-42 (Andy's custom build): when does a song become the MAIN song of the
// set, i.e. the loudest deck on the main mix? The tracklist's startMs is the
// first audible second, but tracks are brought in quietly / EQ'd down, so the
// listener hears the switch much later. mainMs is that later moment.
namespace maindeck {

// A deck has to stay (one of) the loudest for this long before it counts, so
// a quick fader flick doesn't move the song change.
inline constexpr qint64 kHoldMillis = 4 * 1000;
// Within this share of the loudest deck's level a deck counts as loudest too
// (two decks at full volume = both main; a song showing up early is fine).
inline constexpr double kTieRatio = 0.95;

/// How much of the song the EQ lets through, 0..1: the band gains (1 =
/// neutral, 0 = killed) weighted towards the bass, boosts count as 1.
double bandWeightedGain(double low, double mid, double high);

struct Level {
    /// Identifies the song (e.g. its index in the recording's track list).
    int key;
    /// Effective level on the main mix (fader x crossfader x pregain x EQ).
    double gain;
};

class Tracker {
  public:
    /// One measurement covering [tickStartMillis, nowMillis] of the
    /// recording, with the level of every audible deck.
    void tick(const QList<Level>& levels, qint64 tickStartMillis, qint64 nowMillis);
    /// Recording offset at which the song first became the loudest (and
    /// stayed so for kHoldMillis); -1 if it never did.
    qint64 mainSince(int key) const;
    void clear();

  private:
    QHash<int, qint64> m_candidateSince;
    QHash<int, qint64> m_mainSince;
};

} // namespace maindeck
