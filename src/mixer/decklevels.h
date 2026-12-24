#pragma once

#include <array>
#include <memory>
#include <vector>

#include "control/pollingcontrolproxy.h"
#include "engine/engine.h"

class QuickFilterControls;

/// andy-custom CP223: how loud is a deck on the main mix? The one rule for
/// "the loudest deck": the main song of a recording (CP204), the crowd rating,
/// the grid approval of the playing deck and the key smart playlists.
///
/// Level = channel fader x crossfader x gain knob x what the EQ and the deck
/// filter let through (bass counts most) x the stem faders. A muted deck, or a
/// stem file with all its stems down, is silent.
///
/// Main thread only. A deck's controls are looked up on first use, so ask only
/// for decks that exist.
class DeckLevels {
  public:
    DeckLevels();
    ~DeckLevels();

    bool isPlaying(int deckIndex);
    /// Playing and really on the main mix. The EQ doesn't matter here: a song
    /// with its bass killed still counts as played.
    bool isAudible(int deckIndex);
    /// 0 = silent. Also for a deck that isn't playing: how loud it would be.
    double level(int deckIndex);
    /// The audible deck with the highest level; the lower deck number if two
    /// are equally loud. Only decks for which `accept` returns true. -1 = none.
    template<typename Accept>
    int loudestAudible(int numDecks, Accept accept) {
        int best = -1;
        double bestLevel = 0.0;
        for (int i = 0; i < numDecks; ++i) {
            if (!accept(i) || !isAudible(i)) {
                continue;
            }
            const double deckLevel = level(i);
            if (deckLevel > bestLevel) {
                best = i;
                bestLevel = deckLevel;
            }
        }
        return best;
    }

  private:
    struct Deck {
        std::unique_ptr<PollingControlProxy> pPlay;
        std::unique_ptr<PollingControlProxy> pVolume;
        std::unique_ptr<PollingControlProxy> pPregain;
        std::unique_ptr<PollingControlProxy> pOrientation;
        std::unique_ptr<PollingControlProxy> pMute;
        std::unique_ptr<PollingControlProxy> pEqEnabled;
        std::unique_ptr<PollingControlProxy> pEqLow;
        std::unique_ptr<PollingControlProxy> pEqMid;
        std::unique_ptr<PollingControlProxy> pEqHigh;
        std::unique_ptr<PollingControlProxy> pKillLow;
        std::unique_ptr<PollingControlProxy> pKillMid;
        std::unique_ptr<PollingControlProxy> pKillHigh;
        std::unique_ptr<QuickFilterControls> pFilter;
        std::unique_ptr<PollingControlProxy> pStemCount;
        std::array<std::unique_ptr<PollingControlProxy>, mixxx::kMaxSupportedStems> stemVolumes;
        std::array<std::unique_ptr<PollingControlProxy>, mixxx::kMaxSupportedStems> stemMutes;
    };
    const Deck& deck(int deckIndex);
    /// Channel fader x crossfader; 0 when muted or the gain knob is down.
    double mainMixGain(const Deck& deck);
    /// Average of the stem faders, 0..1; 1 for an ordinary track.
    static double stemGain(const Deck& deck);

    std::vector<Deck> m_decks;
    std::unique_ptr<PollingControlProxy> m_pXfader;
};
