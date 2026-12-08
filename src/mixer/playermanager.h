#pragma once

#include <gtest/gtest_prod.h>

#include <QElapsedTimer>
#include <QList>
#include <QMap>
#include <QObject>
#include <optional>
#include <utility>
#include <vector>

#include "analyzer/trackanalysisscheduler.h"
#include "engine/channelhandle.h"
#include "preferences/usersettings.h"
#include "track/track_decl.h"
#include "util/compatibility/qmutex.h"
#include "util/parented_ptr.h"
#include "util/performancetimer.h"

class AutoHeadphones;
class Auxiliary;
class BaseTrackPlayer;
class ControlObject;
class Deck;
class EffectsManager;
class EngineMixer;
class Library;
class Microphone;
class PreviewDeck;
class Sampler;
class SamplerBank;
class SoundManager;
class ControlProxy;

// For mocking PlayerManager
class PlayerManagerInterface : public QObject {
    Q_OBJECT
  public:
    virtual ~PlayerManagerInterface() = default;

    virtual BaseTrackPlayer* getPlayer(const QString& group) const = 0;
    virtual BaseTrackPlayer* getPlayer(const ChannelHandle& channelHandle) const = 0;

    // Get the deck as BaseTrackPlayer by its deck index
    // to allow unit test to return a mocked Deck
    virtual BaseTrackPlayer* getDeckBase(int deckIndex) const = 0;

    virtual int numberOfDecks() const = 0;

    // Get the preview deck by its index.
    virtual PreviewDeck* getPreviewDeck(int previewPlayerIndex) const = 0;

    virtual int numberOfPreviewDecks() const = 0;

    // Get the sampler by its index
    virtual Sampler* getSampler(int samplerIndex) const = 0;

    virtual int numberOfSamplers() const = 0;

  signals:
    // Emitted when the number of decks changes.
    void numberOfDecksChanged(int decks);
    void numberOfSamplersChanged(int samplers);
};

class PlayerManager : public PlayerManagerInterface {
    Q_OBJECT
  public:
    PlayerManager(UserSettingsPointer pConfig,
            SoundManager* pSoundManager,
            EffectsManager* pEffectsManager,
            EngineMixer* pEngine);
    ~PlayerManager() override;

    // Add a deck to the PlayerManager
    // (currently unused, kept for consistency with other types)
    void addDeck();

    // Add number of decks according to configuration.
    void addConfiguredDecks();

    // Add a sampler to the PlayerManager
    void addSampler();

    // Load samplers from samplers.xml file in config directory
    void loadSamplers();

    // Add a PreviewDeck to the PlayerManager
    void addPreviewDeck();

    // Add a microphone to the PlayerManager
    void addMicrophone();

    // Add an auxiliary input to the PlayerManager
    void addAuxiliary();

    /// A playing deck at or below this loudness counts as muted and may be
    /// loaded over. AutoHeadphones::loudness() is exactly 0 for a deck whose
    /// fader is down, whose EQs are all down/killed, whose stems are all down,
    /// that is muted or that is not routed to main; the margin only absorbs
    /// float noise, it is not "quiet enough".
    static constexpr double kMutedLoudness = 0.001;

    /// Picks the deck a "load into the next available deck" should target.
    /// One entry per *visible* deck: `playing` is its play CO, `loudness` its
    /// AutoHeadphones loudness, empty for a deck with no track. `lastTarget` is
    /// the deck the previous load went to, -1 for none. Returns -1 when no deck
    /// may be loaded over.
    ///
    /// Andy's rule (2026-09-18), replacing the "first empty, then first
    /// stopped" rule of CP41:
    ///
    ///  1. Repeated loads *alternate* over the decks that are not playing:
    ///     1, 2, 1, 2, … so a second load does not land on deck 1 again. A deck
    ///     that is playing is skipped, so with deck 1 live every load goes to
    ///     deck 2.
    ///  2. If every deck is playing, the load goes to one that is playing but
    ///     **inaudible**, quietest first. Before, he had to stop that deck by
    ///     hand first and had already stopped the wrong one that way.
    ///  3. If every deck is playing *and* audible, the load is refused —
    ///     unchanged CP41 behaviour, and why we never spill into a hidden deck.
    static int chooseLoadTargetDeck(const std::vector<bool>& playing,
            const std::vector<std::optional<double>>& loudness,
            int lastTarget);

    // Returns true if the group is a deck group. If index is non-NULL,
    // populates it with the deck number (1-indexed).
    static bool isDeckGroup(const QString& group, int* number = nullptr);

    // Returns true if the group is a sampler group. If index is non-NULL,
    // populates it with the deck number (1-indexed).
    static bool isSamplerGroup(const QString& group, int* number = nullptr);

    // Returns true if the group is a preview deck group. If index is non-NULL,
    // populates it with the deck number (1-indexed).
    static bool isPreviewDeckGroup(const QString& group, int* number = nullptr);

    // Get a BaseTrackPlayer (Deck, Sampler or PreviewDeck) by its group.
    // Auxiliaries and microphones are not players.
    BaseTrackPlayer* getPlayer(const QString& group) const override;
    // Get a BaseTrackPlayer (Deck, Sampler or PreviewDeck) by its handle.
    BaseTrackPlayer* getPlayer(const ChannelHandle& handle) const override;

    // Get the deck by its index.
    Deck* getDeck(int deckIndex) const;
    BaseTrackPlayer* getDeckBase(int deckIndex) const override;

    // Return the number of players. Thread-safe.
    int numberOfDecks() const override;

    // Get the preview deck by its index.
    PreviewDeck* getPreviewDeck(int previewDeckIndex) const override;
    // Return the number of preview decks. Thread-safe.
    int numberOfPreviewDecks() const override;

    // Get the sampler by its index.
    Sampler* getSampler(int samplerIndex) const override;
    // Return the number of samplers. Thread-safe.
    int numberOfSamplers() const override;

    // Returns the track that was last ejected or unloaded. Can return nullptr or
    // invalid TrackId in case of error.
    TrackPointer getLastEjectedTrack() const;
    TrackPointer getSecondLastEjectedTrack() const;

    // Get the microphone by its number. Microphones are numbered starting with 1.
    Microphone* getMicrophone(unsigned int microphone) const;

    // Get the auxiliary by its number. Auxiliaries are numbered starting with 1.
    Auxiliary* getAuxiliary(unsigned int auxiliary) const;

    // Binds signals between PlayerManager and Library. The library
    // must exist at least for the lifetime of this instance.
    void bindToLibrary(Library* pLibrary);

    QStringList getVisualPlayerGroups();

    // Returns the group for the ith sampler where i is zero indexed
    static QString groupForSampler(int i) {
        DEBUG_ASSERT(i >= 0);
        return QStringLiteral("[Sampler") + QString::number(i + 1) + QChar(']');
    }

    // Returns the group for the ith deck where i is zero indexed
    static QString groupForDeck(int i) {
        DEBUG_ASSERT(i >= 0);
        return QStringLiteral("[Channel") + QString::number(i + 1) + QChar(']');
    }

#ifdef __STEM__
    // Returns the group for the deck and stem where deckIndex and stemIndex are zero based
    static QString groupForDeckStem(int deckIdx, int stemIdx) {
        DEBUG_ASSERT(deckIdx >= 0 && stemIdx >= 0 && stemIdx < mixxx::kMaxSupportedStems);
        return QStringLiteral("[Channel") + QString::number(deckIdx + 1) +
                QStringLiteral("_Stem") + QChar('1' + stemIdx) + QChar(']');
    }

    // Returns the group for the deck and stem where deckIndex and stemInde are zero based
    static QString groupForDeckStem(const QString& channel, int stemIdx) {
        DEBUG_ASSERT(!channel.isEmpty() && stemIdx >= 0 && stemIdx < mixxx::kMaxSupportedStems);
        return channel.chopped(1) +
                QStringLiteral("_Stem") + QChar('1' + stemIdx) + QChar(']');
    }
#endif

    // Returns the group for the ith PreviewDeck where i is zero indexed
    static QString groupForPreviewDeck(int i) {
        DEBUG_ASSERT(i >= 0);
        return QStringLiteral("[PreviewDeck") + QString::number(i + 1) + QChar(']');
    }

    // Returns the group for the ith Microphone where i is zero indexed
    static QString groupForMicrophone(int i) {
        DEBUG_ASSERT(i >= 0);
        // Before Mixxx had multiple microphone support the first microphone had
        // the group [Microphone]. For backwards compatibility we keep it that
        // way.
        if (i > 0) {
            return QStringLiteral("[Microphone") + QString::number(i + 1) + QChar(']');
        } else {
            return QStringLiteral("[Microphone]");
        }
    }

    // Returns the group for the ith Auxiliary where i is zero indexed
    static QString groupForAuxiliary(int i) {
        DEBUG_ASSERT(i >= 0);
        return QStringLiteral("[Auxiliary") + QString::number(i + 1) + QChar(']');
    }

  public:
    /// andy-custom (CP135): the next slotCloneDeck() (a deck-to-deck drop)
    /// moves the track instead of copying it. Set around the drop emit only.
    static void setNextCloneIsMove(bool move) {
        s_nextCloneIsMove = move;
    }
    /// andy-custom (CP158): a deck dropped onto a preview deck - the next load
    /// into targetGroup (within a few seconds) takes over the source deck's
    /// tempo + key. The load goes through the library first (async), hence
    /// the time limit instead of a plain flag.
    static void requestTempoFrom(const QString& sourceGroup, const QString& targetGroup) {
        s_tempoFromSource = sourceGroup;
        s_tempoFromTarget = targetGroup;
        s_tempoFromTimer.start();
    }
    /// Returns the source group if a request for targetGroup is pending (and
    /// consumes it), else an empty string.
    static QString takeTempoFrom(const QString& targetGroup) {
        constexpr qint64 kTempoFromMaxAgeMs = 5000;
        if (s_tempoFromTarget != targetGroup || !s_tempoFromTimer.isValid()) {
            return QString();
        }
        const bool fresh = s_tempoFromTimer.elapsed() <= kTempoFromMaxAgeMs;
        s_tempoFromTarget.clear();
        s_tempoFromTimer.invalidate();
        QString source = std::exchange(s_tempoFromSource, QString());
        return fresh ? source : QString();
    }

  public slots:
    // Slots for loading tracks into a Player, which is either a Sampler or a Deck
#ifdef __STEM__
    void slotLoadTrackToPlayer(TrackPointer pTrack,
            const QString& group,
            mixxx::StemChannelSelection stemMask,
            bool play);
#else
    void slotLoadTrackToPlayer(TrackPointer pTrack, const QString& group, bool play);
#endif
    void slotLoadLocationToPlayer(const QString& location, const QString& group, bool play);
    void slotLoadLocationToPlayerMaybePlay(const QString& location, const QString& group);

    void slotCloneDeck(const QString& source_group, const QString& target_group);
    /// andy-custom (CP97): stem/original swap into `targetGroup`.
    void slotLoadCounterpartAligned(TrackPointer pTrack,
            const QString& targetGroup,
            const QString& sourceGroup,
            double signedOffsetSeconds);

    // Slots for loading tracks to decks
    void slotLoadTrackIntoNextAvailableDeck(TrackPointer pTrack);
    void slotLoadLocationIntoNextAvailableDeck(const QString& location, bool play = false);
    // Loads the location to the deck. deckNumber is 1-indexed
    void slotLoadToDeck(const QString& location, int deckNumber);

    // Loads the location to the preview deck. previewDeckNumber is 1-indexed
    void slotLoadToPreviewDeck(const QString& location, int previewDeckNumber);
    // Slots for loading tracks to samplers
    void slotLoadTrackIntoNextAvailableSampler(TrackPointer pTrack);
    // Loads the location to the sampler. samplerNumber is 1-indexed
    void slotLoadToSampler(const QString& location, int samplerNumber);

    void slotChangeNumDecks(double v);
    void slotChangeNumSamplers(double v);
    void slotChangeNumPreviewDecks(double v);
    void slotChangeNumMicrophones(double v);
    void slotChangeNumAuxiliaries(double v);

  protected slots:
    FRIEND_TEST(PlayerManagerTest, UnEjectInvalidTrackIdTest);
    void slotSaveEjectedTrack(TrackPointer track);

  private slots:
    void slotAnalyzeTrack(TrackPointer track);

    void onTrackAnalysisProgress(TrackId trackId, AnalyzerProgress analyzerProgress);
    void onTrackAnalysisFinished();

  signals:
    void loadLocationToPlayer(const QString& location, const QString& group, bool play);

    // Emitted when the user tries to enable a microphone talkover control when
    // there is no input configured.
    void noMicrophoneInputConfigured();

    // Emitted when the user tries to enable an auxiliary `main_mix` control
    // when there is no input configured.
    void noAuxiliaryInputConfigured();

    // Emitted when the user tries to enable deck passthrough when there is no
    // input configured.
    void noDeckPassthroughInputConfigured();

    // Emitted when the user tries to enable vinyl control when there is no
    // input configured.
    void noVinylControlInputConfigured();

    void trackAnalyzerProgress(TrackId trackId, AnalyzerProgress analyzerProgress);
    void trackAnalyzerIdle();

  private:
    TrackPointer lookupTrack(QString location);
    // Must hold m_mutex before calling this method. Internal method that
    // creates a new deck.
    /// andy-custom N5: the deck's track into preview deck 1 at the deck's
    /// position, tempo and key (CP158), playing. Pressed again while that
    /// preview still plays = stop it.
    void andyPreviewDeck(const QString& deckGroup);
    void addDeckInner();
    // Must hold m_mutex before calling this method. Internal method that
    // creates a new sampler.
    void addSamplerInner();
    // Must hold m_mutex before calling this method. Internal method that
    // creates a new preview deck.
    void addPreviewDeckInner();
    // Must hold m_mutex before calling this method. Internal method that
    // creates a new microphone.
    void addMicrophoneInner();
    // Must hold m_mutex before calling this method. Internal method that
    // creates a new auxiliary.
    void addAuxiliaryInner();

    // Used to protect access to PlayerManager state across threads.
    mutable QT_RECURSIVE_MUTEX m_mutex;

    PerformanceTimer m_cloneTimer;
    QString m_lastLoadedPlayer;

    UserSettingsPointer m_pConfig;
    Library* m_pLibrary;
    SoundManager* m_pSoundManager;
    EffectsManager* m_pEffectsManager;
    EngineMixer* m_pEngine;
    SamplerBank* m_pSamplerBank;
    // Parented to this; notified when a deck gets a new track.
    AutoHeadphones* m_pAutoHeadphones = nullptr;
    // Deck index the last "load into the next available deck" went to, so the
    // next one alternates instead of landing on deck 1 again (findLoadTarget-
    // DeckInList). -1 = no load yet; guarded by m_mutex like the load slots.
    int m_lastLoadTargetDeck = -1;
    std::unique_ptr<ControlObject> m_pCONumDecks;
    std::unique_ptr<ControlObject> m_pCONumSamplers;
    std::unique_ptr<ControlObject> m_pCONumPreviewDecks;
    /// andy-custom N5 (Andy 2026-12-08 12:43): [ChannelN],andy_preview_deck -
    /// controller transport pad 2 and Ctrl+Shift+N set it. N6: also
    /// [ChannelN],andy_hotcue_bank (on-screen pads show 1-8 / 9-16).
    std::vector<std::unique_ptr<ControlObject>> m_andyPreviewDeckButtons;
    QString m_andyPreviewFrom; ///< the deck the preview deck plays right now (N5)
    std::unique_ptr<ControlObject> m_pCONumMicrophones;
    std::unique_ptr<ControlObject> m_pCONumAuxiliaries;
    parented_ptr<ControlProxy> m_pAutoDjEnabled;

    TrackAnalysisScheduler::Pointer m_pTrackAnalysisScheduler;

    TrackId m_secondLastEjectedTrackId;
    TrackId m_lastEjectedTrackId;

    QList<Deck*> m_decks;
    QList<Sampler*> m_samplers;
    QList<PreviewDeck*> m_previewDecks;
    QList<Microphone*> m_microphones;
    QList<Auxiliary*> m_auxiliaries;
    QMap<ChannelHandle, BaseTrackPlayer*> m_players;
    static inline bool s_nextCloneIsMove = false;
    static inline QString s_tempoFromSource;
    static inline QString s_tempoFromTarget;
    static inline QElapsedTimer s_tempoFromTimer;
};
