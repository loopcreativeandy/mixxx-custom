#pragma once

#include <QScopedPointer>
#include <memory>
#include <vector>

#include "engine/beatclick.h"
#include "engine/channels/enginechannel.h"
#include "preferences/usersettings.h"
#include "soundio/soundmanagerutil.h"
#include "track/track_decl.h"
#include "util/samplebuffer.h"

class EnginePregain;
class EngineBuffer;
class EngineMixer;
class ControlPushButton;
class ControlPotmeter;
class ControlProxy;

class EngineDeck : public EngineChannel, public AudioDestination {
    Q_OBJECT
  public:
    EngineDeck(
            const ChannelHandleAndGroup& handleGroup,
            UserSettingsPointer pConfig,
            EngineMixer* pMixingEngine,
            EffectsManager* pEffectsManager,
            EngineChannel::ChannelOrientation defaultOrientation,
            bool primaryDeck);
    ~EngineDeck() override;

    void process(CSAMPLE* pOutput, const std::size_t bufferSize) override;
    void collectFeatures(GroupFeatureState* pGroupFeatures) const override;

    // postProcessLocalBpm() is called on all decks to update the localBpm after
    // process() is done. Updated localBpms for all decks are required for the
    // postProcess() step, to avoid issues with the order they are processed.
    // It cannot be done during process() because it relies that the localBpm
    // of all decks are on their old values.
    void postProcessLocalBpm() override;

    // Update beat distances, sync modes, and other values that are only known
    // after all other processing is done.
    void postProcess(const std::size_t bufferSize) override;

    // TODO(XXX) This hack needs to be removed.
    EngineBuffer* getEngineBuffer() override;

    // Pre-EQ headphone cue: hand the mixer the signal captured before the EQ /
    // pre-fader effects, but only while the global toggle was on for the last
    // process() call. nullptr otherwise → mixer uses the normal post-EQ buffer.
    CSAMPLE* getPreFaderBuffer() override {
        return m_bPreFaderBufferValid ? m_preFaderBuffer.data() : nullptr;
    }

    EngineChannel::ActiveState updateActiveState() override;

    // This is called by SoundManager whenever there are new samples from the
    // configured input to be processed. This is run in the callback thread of
    // the soundcard this AudioDestination was registered for! Beware, in the
    // case of multiple soundcards, this method is not re-entrant but it may be
    // concurrent with EngineMixer processing.
    void receiveBuffer(const AudioInput& input,
            const CSAMPLE* pBuffer,
            unsigned int nFrames) override;

    // Called by SoundManager whenever the passthrough input is connected to a
    // soundcard input.
    void onInputConfigured(const AudioInput& input) override;

    // Called by SoundManager whenever the passthrough input is disconnected
    // from a soundcard input.
    void onInputUnconfigured(const AudioInput& input) override;

    // Return whether or not passthrough is active
    bool isPassthroughActive() const;

#ifdef __STEM__
    // Clone the stem state (gain and volume) from deckToClone to this. Doesn't
    // check if the loaded track is a stem so this should only be used in case
    // of stem track
    void cloneStemState(const EngineDeck* deckToClone);

    bool isPreviewDeck() const {
        return m_bIsPreviewDeck;
    }
    /// andy-custom (Andy 2026-12-08): frame positions of the loaded track's bar
    /// and phrase ONEs for the preview beat click (main thread; no-op on other decks).
    void setBeatClickOnes(std::vector<double> barOnes, std::vector<double> phraseOnes);
    void addStemHandle(const ChannelHandleAndGroup& stemHandleGroup);
    static QString getGroupForStem(QStringView deckGroup, int stemIdx);
#endif

  signals:
    void noPassthroughInputConfigured();

  public slots:
    void slotPassthroughToggle(double v);
    void slotPassthroughChangeRequest(double v);
#ifdef __STEM__
    void slotTrackLoaded(TrackPointer pNewTrack, TrackPointer);
#endif

  private:
#ifdef __STEM__
    // Process multiple channels and mix them together into the passed buffer
    void processStem(CSAMPLE* pOutput, const std::size_t bufferSize);
#endif

    std::vector<ChannelHandleAndGroup> m_stems;
    std::vector<CSAMPLE_GAIN> m_stemsGainCache;

    UserSettingsPointer m_pConfig;
    EngineBuffer* m_pBuffer;
    EnginePregain* m_pPregain;

#ifdef __STEM__
    // Stem buffer used to retrieve all the channel to mix together
    mixxx::SampleBuffer m_stemBuffer;
    std::unique_ptr<ControlObject> m_pStemCount;
    std::vector<std::unique_ptr<ControlPotmeter>> m_stemGain;
    std::vector<std::unique_ptr<ControlPushButton>> m_stemMute;
    bool m_stemClonedState;
    // Stem cue ([Master],stem_cue_N): per stem slot, how much of the cue tap is
    // the raw stem (1) vs. the stem as the main mix hears it (0). Cached per
    // callback so toggling ramps instead of clicking.
    std::vector<std::unique_ptr<ControlProxy>> m_stemCue;
    std::vector<CSAMPLE_GAIN> m_stemCueWeightCache;
#endif

    // Begin vinyl passthrough fields
    QScopedPointer<ControlObject> m_pInputConfigured;
    ControlPushButton* m_pPassing;
    bool m_bPassthroughIsActive;
    bool m_bPassthroughWasActive;

    // Pre-EQ headphone cue: signal tapped after pregain but before the EQ /
    // pre-fader effect racks. Captured in process() only while the global
    // [Master],headphone_pre_eq toggle is on; m_bPreFaderBufferValid tells the
    // mixer whether the copy in m_preFaderBuffer is current for this callback.
    std::unique_ptr<ControlProxy> m_pHeadphonePreEq;
    mixxx::SampleBuffer m_preFaderBuffer;
    bool m_bPreFaderBufferValid;

    // Beatgrid check click. Only preview decks get the controls and run the
    // click, so the click can never end up in a live mix from a main deck.
    const bool m_bIsPreviewDeck;
    std::unique_ptr<ControlProxy> m_pBeatClickEnabled;
    std::unique_ptr<ControlProxy> m_pBeatClickGain;
    BeatClick m_beatClick;
    std::unique_ptr<ControlProxy> m_pBeatPrev;
    std::unique_ptr<ControlProxy> m_pBeatNext;
    // beat_prev / beat_next value in frames, NaN when unknown.
    static double beatFrameOf(const ControlProxy* pBeat);
};
