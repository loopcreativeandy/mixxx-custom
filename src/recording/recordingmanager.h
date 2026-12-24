#pragma once

#include <QFileInfo>

#include <QElapsedTimer>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <memory>
#include <vector>

#include "control/controlobject.h"
#include "control/pollingcontrolproxy.h"
#include "library/settracklist.h"
#include "recording/maindeck.h"
#include "preferences/usersettings.h"
#include "track/track_decl.h"
#include "track/trackid.h"

class EngineMixer;
class QuickFilterControls;
class ControlPushButton;
class ControlProxy;
class QDateTime;

/// The RecordingManager is a central class and manages
/// the recording feature of Mixxx.
///
/// There is exactly one instance of this class
///
/// All methods in this class are thread-safe
///
/// Note: The RecordingManager lives in the GUI thread
class RecordingManager : public QObject {
    Q_OBJECT
  public:
    RecordingManager(UserSettingsPointer pConfig, EngineMixer* pEngine);
    ~RecordingManager() override = default;

    // This will try to start recording. If successful, slotIsRecording will be
    // called and a signal isRecording will be emitted.
    // The method computes the filename based on date/time information.
    void startRecording();
    void stopRecording();
    bool isRecordingActive() const;
    void setRecordingDir();
    QString& getRecordingDir();
    // Returns the currently recording file
    const QString& getRecordingFile() const;
    const QString& getRecordingLocation() const;

  signals:
    // Emits the cumulative number of bytes currently recorded.
    void bytesRecorded(int);
    void isRecording(bool);
    void durationRecorded(const QString&);

  public slots:
    void slotIsRecording(bool recording, bool error);
    void slotBytesRecorded(int);
    void slotDurationRecorded(quint64);
    void slotSetRecording(bool recording);
    void slotToggleRecording(double value);

  public:
    /// andy-custom CP218: Mixxx is closed while recording. The engine closes
    /// the file when it is destroyed, too late for isRecording(false) to get
    /// here - so the name and tracklist are collected first (controls, decks
    /// and live session still exist) and applied once the engine is gone.
    void prepareForQuit();
    void finishForQuit();

  private slots:
    void slotPlayedTick();

  private:
    friend class RecordingManagerTest;

    // CP124/CP128: short recordings (<= 10 tracks) are renamed on stop to Andy's set
    // naming convention, see recording/recordingname.h.
    struct PlayedTrack {
        // CP218: a copy, no TrackPointer. Mixxx saves a track's edits (hotcues,
        // play count, BPM ...) when its last pointer goes away; holding every
        // song until the recording stops would lose them all in a crash.
        TrackId id;
        QString location;
        QString artist;
        QString title;
        qint64 playedMillis = 0;
        // CP130: offset of the first audible moment within the recording.
        qint64 firstAudibleMillis = 0;
    };
    struct PendingRename {
        QString location;
        QString cueLocation;
        QString dateTimeBase;
        QStringList titles;
        bool zoukMode = true;
        // CP130: the set's tracklist, stored with the recording once it is
        // closed (any track count; the rename only happens for 1-10 titles).
        QList<mixxx::settracklist::Entry> tracklist;
        // CP203: recorded during a live session -> <date>_<time>_<Style>_<Event>
        // for every file (split parts get _part2, _part3 ...), regardless of
        // the track count. Empty = no live session.
        QString liveBase;
        // CP203: base paths (no extension) of all files of this recording;
        // more than one only for split recordings.
        QStringList fileBases;
        QString fileExtension;
    };
    // Every deck counts on its own while it is audible on the main mix (not
    // only the single loudest deck: with two decks at the same level that
    // always picked deck 1, so deck 2's tracks went missing from the name).
    struct DeckProxies {
        std::unique_ptr<PollingControlProxy> pPlay;
        std::unique_ptr<PollingControlProxy> pVolume;
        std::unique_ptr<PollingControlProxy> pPregain;
        std::unique_ptr<PollingControlProxy> pOrientation;
        std::unique_ptr<PollingControlProxy> pMute;
        // IDEA-42: what the EQ (low/mid/high + kills) and the deck filter let
        // through, for the main (loudest) song.
        std::unique_ptr<PollingControlProxy> pEqEnabled;
        std::unique_ptr<PollingControlProxy> pEqLow;
        std::unique_ptr<PollingControlProxy> pEqMid;
        std::unique_ptr<PollingControlProxy> pEqHigh;
        std::unique_ptr<PollingControlProxy> pKillLow;
        std::unique_ptr<PollingControlProxy> pKillMid;
        std::unique_ptr<PollingControlProxy> pKillHigh;
        std::shared_ptr<QuickFilterControls> pFilter;
    };
    const DeckProxies& deckProxies(int deckIndex);
    /// Volume fader x crossfader of the deck on the main mix.
    double mainMixGain(const DeckProxies& deck);
    bool isDeckAudible(int deckIndex);
    /// IDEA-42: the deck's level for picking the main song (0 = not audible):
    /// main-mix gain x pregain x what EQ and filter let through.
    double deckLevel(int deckIndex);
    /// Index of the song in m_playedTracks.
    int accrueTrack(const TrackPointer& pTrack, qint64 elapsedMillis);
    void prepareAutoRename();
    void performAutoRename();
    /// Returns the recording's location after the rename (unchanged if none).
    QString renameRecording(const QFileInfo& oldInfo);
    /// CP203: renames every file of a live-session recording (+ .cue files);
    /// returns the first file's location after the rename.
    QString renameLiveRecording();
    /// CP203: remembers the running live session's style + event name (if any).
    void captureLiveSession();
    QString m_liveEvent;
    QString m_liveStyle;
    QStringList m_recordingFileBases;
    QString m_recordingFileExtension;
    QList<PlayedTrack> m_playedTracks;
    // IDEA-42: keyed by the index in m_playedTracks.
    maindeck::Tracker m_mainTracker;
    QTimer m_playedTimer;
    QElapsedTimer m_lastPlayedTick;
    QElapsedTimer m_recordingClock;
    std::vector<DeckProxies> m_deckProxies;
    std::unique_ptr<PollingControlProxy> m_pXfader;
    QString m_dateTimeBase;
    PendingRename m_pendingRename;

    QString formatDateTimeForFilename(const QDateTime& dateTime) const;
    // slotBytesRecorded just noticed that recording must be interrupted
    // to split the file. The nth filename will follow the date/time
    // name of the first split but with a suffix.
    void splitContinueRecording();
    void warnFreespace();
    std::unique_ptr<ControlObject> m_pCoRecStatus;
    std::unique_ptr<ControlPushButton> m_pToggleRecording;

    quint64 getFileSplitSize();
    unsigned int getFileSplitSeconds();
    qint64 getFreeSpace();

    UserSettingsPointer m_pConfig;
    QString m_recordingDir;
    // the base file
    QString m_recording_base_file;
    // filename without path
    QString m_recordingFile;
    // Absolute file
    QString m_recordingLocation;

    bool m_bRecording;
    bool m_dfSilence;
    qint64 m_dfCounter;

    // will be a very large number
    quint64 m_iNumberOfBytesRecorded;
    quint64 m_iNumberOfBytesRecordedSplit;
    quint64 m_split_size;
    unsigned int m_split_time;
    int m_iNumberSplits;
    unsigned int m_secondsRecorded;
    unsigned int m_secondsRecordedSplit;
    QString getRecordedDurationStr(unsigned int duration);
};
