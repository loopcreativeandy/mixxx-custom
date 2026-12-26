#pragma once

#include "control/controlobject.h"
#include "mixer/playerinfo.h"

/// The PlayerInfo of the running app, for tests that use a library table model:
/// the models ask it which songs are playing. As a member it must come before
/// the model.
class PlayerInfoForTest {
  public:
    PlayerInfoForTest()
            : m_crossfader(ConfigKey("[Master]", "crossfader")),
              m_numDecks(ConfigKey("[App]", "num_decks")),
              m_numSamplers(ConfigKey("[App]", "num_samplers")),
              m_numPreviewDecks(ConfigKey("[App]", "num_preview_decks")) {
        // Another test may have left one behind that was made on first use.
        PlayerInfo::destroy();
        PlayerInfo::create();
    }
    ~PlayerInfoForTest() {
        PlayerInfo::destroy();
    }
    PlayerInfoForTest(const PlayerInfoForTest&) = delete;
    PlayerInfoForTest& operator=(const PlayerInfoForTest&) = delete;

  private:
    ControlObject m_crossfader;
    ControlObject m_numDecks;
    ControlObject m_numSamplers;
    ControlObject m_numPreviewDecks;
};
