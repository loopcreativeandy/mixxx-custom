#include "mixer/decklevels.h"

#include <algorithm>

#include "engine/channels/enginechannel.h"
#include "engine/enginexfader.h"
#include "mixer/playermanager.h"
#include "recording/maindeck.h"
#include "waveform/renderers/waveformrenderersignalbase.h"

namespace {
// Below this main-mix gain (channel fader x crossfader) a deck is not audible.
constexpr double kAudibleGain = 0.1;
// Same pregain cut-off PlayerInfo uses for the "currently playing" deck.
constexpr double kMinPregain = 0.25;

std::unique_ptr<PollingControlProxy> optionalProxy(const QString& group, const QString& item) {
    return std::make_unique<PollingControlProxy>(group,
            item,
            ControlFlag::AllowMissingOrInvalid | ControlFlag::NoWarnIfMissing);
}
} // namespace

DeckLevels::DeckLevels() = default;
DeckLevels::~DeckLevels() = default;

const DeckLevels::Deck& DeckLevels::deck(int deckIndex) {
    while (static_cast<int>(m_decks.size()) <= deckIndex) {
        const QString group = PlayerManager::groupForDeck(static_cast<int>(m_decks.size()));
        Deck deck;
        deck.pPlay = std::make_unique<PollingControlProxy>(group, QStringLiteral("play"));
        deck.pVolume = std::make_unique<PollingControlProxy>(group, QStringLiteral("volume"));
        deck.pPregain = std::make_unique<PollingControlProxy>(group, QStringLiteral("pregain"));
        deck.pOrientation = std::make_unique<PollingControlProxy>(
                group, QStringLiteral("orientation"));
        deck.pMute = std::make_unique<PollingControlProxy>(group, QStringLiteral("mute"));
        const QString eqGroup = QStringLiteral("[EqualizerRack1_%1_Effect1]").arg(group);
        deck.pEqEnabled = optionalProxy(eqGroup, QStringLiteral("enabled"));
        deck.pEqLow = optionalProxy(eqGroup, QStringLiteral("parameter1"));
        deck.pEqMid = optionalProxy(eqGroup, QStringLiteral("parameter2"));
        deck.pEqHigh = optionalProxy(eqGroup, QStringLiteral("parameter3"));
        deck.pKillLow = optionalProxy(eqGroup, QStringLiteral("button_parameter1"));
        deck.pKillMid = optionalProxy(eqGroup, QStringLiteral("button_parameter2"));
        deck.pKillHigh = optionalProxy(eqGroup, QStringLiteral("button_parameter3"));
        deck.pFilter = std::make_unique<QuickFilterControls>(group);
        deck.pStemCount = optionalProxy(group, QStringLiteral("stem_count"));
        for (int stem = 0; stem < mixxx::kMaxSupportedStems; ++stem) {
            // Same name as PlayerManager::groupForDeckStem(), which only
            // exists in builds with stem support.
            const QString stemGroup = group.chopped(1) +
                    QStringLiteral("_Stem%1]").arg(stem + 1);
            deck.stemVolumes[stem] = optionalProxy(stemGroup, QStringLiteral("volume"));
            deck.stemMutes[stem] = optionalProxy(stemGroup, QStringLiteral("mute"));
        }
        m_decks.push_back(std::move(deck));
    }
    if (!m_pXfader) {
        m_pXfader = std::make_unique<PollingControlProxy>(
                QStringLiteral("[Master]"), QStringLiteral("crossfader"));
    }
    return m_decks[deckIndex];
}

double DeckLevels::mainMixGain(const Deck& deck) {
    if (deck.pPregain->get() <= kMinPregain || deck.pMute->get() > 0.0) {
        return 0.0;
    }
    CSAMPLE_GAIN xfl, xfr;
    // Same simplification as PlayerInfo::updateCurrentPlayingDeck().
    EngineXfader::getXfadeGains(
            m_pXfader->get(), 1.0, 0.0, MIXXX_XFADER_ADDITIVE, false, &xfl, &xfr);
    const auto orient = static_cast<int>(deck.pOrientation->get());
    double xfvol = 1.0;
    if (orient == EngineChannel::LEFT) {
        xfvol = xfl;
    } else if (orient == EngineChannel::RIGHT) {
        xfvol = xfr;
    }
    return deck.pVolume->get() * xfvol;
}

// static
double DeckLevels::stemGain(const Deck& deck) {
    const int stems = deck.pStemCount->valid()
            ? std::min(static_cast<int>(deck.pStemCount->get()), mixxx::kMaxSupportedStems)
            : 0;
    if (stems <= 0) {
        return 1.0;
    }
    double sum = 0.0;
    for (int stem = 0; stem < stems; ++stem) {
        if (deck.stemMutes[stem]->valid() && deck.stemMutes[stem]->get() > 0.0) {
            continue;
        }
        sum += deck.stemVolumes[stem]->valid()
                ? std::clamp(deck.stemVolumes[stem]->get(), 0.0, 1.0)
                : 1.0;
    }
    return sum / stems;
}

bool DeckLevels::isPlaying(int deckIndex) {
    return deck(deckIndex).pPlay->get() != 0.0;
}

bool DeckLevels::isAudible(int deckIndex) {
    const Deck& d = deck(deckIndex);
    return d.pPlay->get() != 0.0 && mainMixGain(d) >= kAudibleGain && stemGain(d) > 0.0;
}

double DeckLevels::level(int deckIndex) {
    const Deck& d = deck(deckIndex);
    double low = 1.0;
    double mid = 1.0;
    double high = 1.0;
    // A missing enabled control (other EQ setups) counts as on.
    const bool eqOn = !d.pEqEnabled->valid() || d.pEqEnabled->get() > 0.0;
    if (eqOn) {
        const auto band = [](const PollingControlProxy& gain,
                                  const PollingControlProxy& kill) {
            if (kill.valid() && kill.get() > 0.0) {
                return 0.0;
            }
            return gain.valid() ? gain.get() : 1.0;
        };
        low = band(*d.pEqLow, *d.pKillLow);
        mid = band(*d.pEqMid, *d.pKillMid);
        high = band(*d.pEqHigh, *d.pKillHigh);
    }
    const auto filter = d.pFilter->gains();
    return mainMixGain(d) * d.pPregain->get() * stemGain(d) *
            maindeck::bandWeightedGain(low * filter.low, mid * filter.mid, high * filter.high);
}
