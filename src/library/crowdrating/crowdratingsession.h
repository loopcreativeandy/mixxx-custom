#pragma once

#include <memory>

#include "widget/andytoast.h"

#include <QDateTime>
#include <QFile>
#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QTimer>
#include <memory>
#include <vector>

#include "control/pollingcontrolproxy.h"
#include "library/crowdrating/crowdratingstore.h"
#include "mixer/decklevels.h"
#include "preferences/usersettings.h"
#include "track/track_decl.h"
#include "track/trackid.h"

class ControlObject;
class ControlPushButton;
class QColor;
class QLabel;
class QWidget;

// andy-custom: live "worked on the floor" crowd rating.
//
// A live session is started from Options -> "Start Live DJing..." and asks for
// the event name and the style (Fusion / Zouk / other). While it runs, every track that is audible on the main mix
// for >= 30 s is logged as played, and the DJ can rate the audible track with
// [CrowdRating],rate_plus / rate_minus / rate_neutral (keyboard Ctrl++ / Ctrl+-
// / Ctrl+0 by default, mappable to controller buttons) or any track from the
// track context menu. Every entry goes with its timestamp into one JSONL file
// per session in <settings>/live_sessions/, e.g. 261016_fusion-waves.jsonl.
// Nothing is written to the library database or to the track's own rating.
//
// While a deck holds a track rated in this session, [ChannelN],crowd_rating is
// its latest rating (1 worked, 2 didn't work, 3 neutral, 4 excellent ++,
// 5 not at all --, 0 none); skins bind it to WWidgetGroup's "tint" property.
//
// CP205 (IDEA-30/31): five levels (pressing + or - twice within 2 s = ++ / --),
// every press from a deck is its own rating at the song position (a press
// within 20 s song time of the previous one on the same load replaces it), and
// every rating also goes into the own table andy_crowd_ratings so the waveform
// overview can show it ([CrowdRating],show_overview_marks hides the marks).
class CrowdRatingSession : public QObject {
    Q_OBJECT
  public:
    // Kind as int (menus, signals) = static_cast<int>(Level): -2..2.
    using Kind = mixxx::crowdrating::Level;

    CrowdRatingSession(UserSettingsPointer pConfig, QWidget* pMainWindow);
    ~CrowdRatingSession() override;

    // nullptr before the main window created it and after shutdown.
    static CrowdRatingSession* instance();

    bool isActive() const {
        return m_active;
    }
    QString eventName() const {
        return m_eventName;
    }
    // What is being DJed: "Fusion", "Zouk" or free text. Unlike the event
    // name, this is what later goes into the mp3 tags.
    QString style() const {
        return m_style;
    }

    // Rating from the track context menu (any track, not only the audible one).
    void rateTracks(const TrackPointerList& tracks, Kind kind);

    // Called once after startup: if the last session saw activity less than
    // 6 h ago (crash or restart mid-gig), offer to continue it.
    void offerResume();

    // Starts logging to filePath (appends if it exists). resumed = continue
    // an earlier session: restores its ratings and logs session_resume.
    // Public for tests; the UI goes through slotStartOrEndSession()/offerResume().
    bool startSession(const QString& eventName,
            const QString& style,
            const QString& filePath,
            bool resumed);
    void endSession();
    // Counts elapsedMillis of audible time for every audible deck and logs
    // tracks that reach 30 s. Driven by a 1 s timer; public for tests.
    void advance(qint64 elapsedMillis);

    // andy-custom IDEA-29 step 4 (Ctrl+Shift+K approve grid): the PLAYING deck,
    // the loudest of them on the main mix when several play (crowd-rating rule,
    // but a deck only in the headphones still counts when it's the only one playing).
    struct DeckCandidate {
        bool loaded = false;
        bool playing = false;
        double gain = 0; // DeckLevels::level(), 0 when silent
    };
    // Index into `decks`, -1 = none playing. Ties: the lower deck.
    static int pickPlayingDeck(const QList<DeckCandidate>& decks);
    // That deck right now (0-based, -1 = none) and its track.
    int playingDeckForShortcut();
    TrackPointer deckTrack(int deckIndex) const;
    // The floating toast, for other live actions (approval feedback).
    void showNotice(const QString& text, const QColor& accent) {
        showToast(text, accent);
    }

  public slots:
    // Menu entry: asks for the event name and starts, or ends the running one.
    void slotStartOrEndSession();
    // Rates the track that is audible on the main mix right now (Kind as int).
    void slotRateAudible(int kind);

  signals:
    void activeChanged(bool active, const QString& eventName);

  private slots:
    void slotTick();
    void slotTrackChanged(const QString& group, TrackPointer pNewTrack, TrackPointer pOldTrack);

  private:
    struct DeckState {
        QString group;
        std::unique_ptr<ControlObject> pRatingCO;
        std::unique_ptr<PollingControlProxy> pPlayPosition;
        std::unique_ptr<PollingControlProxy> pDuration;
        // "Played" accounting for the track currently loaded
        TrackId trackId;
        // CP223: the other half of the song (stem / original), if any
        TrackId otherHalfId;
        qint64 audibleMillis = 0;
        QDateTime audibleSince;
        bool playLogged = false;
        // CP205: the previous rating press on this load (replace / upgrade rule)
        mixxx::crowdrating::PreviousPress lastPress;
        qint64 lastRowId = -1; // its andy_crowd_ratings row
        QString lastPressT;    // its JSONL timestamp
    };

    void rateAudible(Kind kind);
    // Returns the timestamp written ("t").
    QString writeEntry(const QJsonObject& entry);
    QJsonObject trackEntry(const QString& kind, const TrackPointer& pTrack) const;
    // The deck's controls only exist once the deck does (4 decks enabled).
    static void ensureProxies(DeckState* pDeck);
    int numDecks() const;
    int loudestDeck();
    // Which track is on the deck now (nullptr = none), incl. its other half.
    void setDeckTrack(DeckState* pDeck, const TrackPointer& pTrack);
    // Remembers the latest rating of a track in this session.
    void setLatestRating(const TrackId& trackId, Kind kind);
    // Latest rating of the song on the deck: a stem and its original share it.
    double deckTint(const DeckState& deck) const;
    void updateDeckTints(const TrackId& trackId);
    void clearDeckTints();
    void showToast(const QString& text, Kind kind);
    void showToast(const QString& text, const QColor& accent);


    UserSettingsPointer m_pConfig;
    QPointer<QWidget> m_pMainWindow;

    std::unique_ptr<ControlPushButton> m_pRatePlus;
    std::unique_ptr<ControlPushButton> m_pRateMinus;
    std::unique_ptr<ControlPushButton> m_pRateNeutral;
    std::unique_ptr<ControlObject> m_pSessionActive;
    std::unique_ptr<ControlPushButton> m_pShowOverviewMarks; // CP205, persisted
    DeckLevels m_deckLevels; // CP223: the shared "loudest deck" rule
    std::vector<DeckState> m_decks;

    bool m_active;
    QString m_eventName;
    QString m_style;
    QFile m_file;
    QTimer m_tickTimer;
    QDateTime m_lastTick;
    // Latest rating per track in this session; drives the deck tint.
    struct LatestRating {
        Kind kind;
        int order; // higher = later
    };
    QHash<TrackId, LatestRating> m_latestRating;
    int m_ratingOrder = 0;

    std::unique_ptr<AndyToast> m_pToast; // andy-custom A4: shared toast
};
