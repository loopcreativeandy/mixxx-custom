#include "recording/recordingmanager.h"

#include <QDateTime>
#include <algorithm>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMessageBox>
#include <QMutex>
#include <QStorageInfo>

#include "control/controlpushbutton.h"
#include "engine/enginemixer.h"
#include "engine/sidechain/enginerecord.h"
#include "engine/sidechain/enginesidechain.h"
#include "errordialoghandler.h"
#include "library/crowdrating/crowdratingsession.h"
#include "mixer/playerinfo.h"
#include "mixer/playermanager.h"
#include "moc_recordingmanager.cpp"
#include "recording/defs_recording.h"
#include "recording/recordingname.h"
#include "track/track.h"

#define MIN_DISK_FREE 1024 * 1024 * 1024ll // one gibibyte

namespace {
// A track counts for the auto name once it was audible on the main mix for
// this long in total (same rule as the live crowd-rating session) — skips
// tracks that only flashed up or were only cued in the headphones.
constexpr qint64 kMinPlayedMillisForName = 30 * 1000;
constexpr int kPlayedTickMillis = 1000;
} // namespace

RecordingManager::RecordingManager(UserSettingsPointer pConfig, EngineMixer* pEngine)
        : m_pConfig(pConfig),
          m_recordingDir(""),
          m_recording_base_file(""),
          m_recordingFile(""),
          m_recordingLocation(""),
          m_bRecording(false),
          m_iNumberOfBytesRecorded(0),
          m_iNumberOfBytesRecordedSplit(0),
          m_split_size(0),
          m_split_time(0),
          m_iNumberSplits(0),
          m_secondsRecorded(0),
          m_secondsRecordedSplit(0) {
    m_pToggleRecording = std::make_unique<ControlPushButton>(
            ConfigKey(RECORDING_PREF_KEY, "toggle_recording"));
    connect(m_pToggleRecording.get(),
            &ControlPushButton::valueChanged,
            this,
            &RecordingManager::slotToggleRecording);
    m_pCoRecStatus = std::make_unique<ControlObject>(ConfigKey(RECORDING_PREF_KEY, "status"));
    connect(&m_playedTimer, &QTimer::timeout, this, &RecordingManager::slotPlayedTick);

    m_split_size = getFileSplitSize();
    m_split_time = getFileSplitSeconds();

    // Register EngineRecord with the engine sidechain.
    EngineSideChain* pSidechain = pEngine->getSideChain();
    if (pSidechain) {
        EngineRecord* pEngineRecord = new EngineRecord(m_pConfig);
        connect(pEngineRecord,
                &EngineRecord::isRecording,
                this,
                &RecordingManager::slotIsRecording);
        connect(pEngineRecord,
                &EngineRecord::bytesRecorded,
                this,
                &RecordingManager::slotBytesRecorded);
        connect(pEngineRecord,
                &EngineRecord::durationRecorded,
                this,
                &RecordingManager::slotDurationRecorded);
        pSidechain->addSideChainWorker(pEngineRecord);
    }
}

QString RecordingManager::formatDateTimeForFilename(const QDateTime& dateTime) const {
    // Use a format based on ISO 8601. Windows does not support colons in
    // filenames so we can't use them anywhere.
    QString formatted = dateTime.toString("yyyy-MM-dd_hh'h'mm'm'ss's'");
    return formatted;
}

void RecordingManager::slotSetRecording(bool recording) {
    if (recording && !isRecordingActive()) {
        startRecording();
    } else if (!recording && isRecordingActive()) {
        stopRecording();
    }
}

void RecordingManager::slotToggleRecording(double value) {
    bool toggle = static_cast<bool>(value);
    if (toggle) {
        if (isRecordingActive()) {
            stopRecording();
        } else {
            startRecording();
        }
    }
}

qint64 RecordingManager::getFreeSpace() {
    // returns the free space on the recording location in bytes
    // return -1 if the free space could not be determined
    qint64 rv = -1;
    QStorageInfo storage(m_recordingDir);
    if (storage.isValid()) {
        rv = storage.bytesAvailable();
    }
    return rv;
}

void RecordingManager::startRecording() {
    QString encodingType = m_pConfig->getValueString(
            ConfigKey(RECORDING_PREF_KEY, "Encoding"));
    QString fileExtension = EncoderFactory::getFactory()
                                    .getFormatFor(encodingType)
                                    .fileExtension;

    m_iNumberOfBytesRecordedSplit = 0;
    m_secondsRecordedSplit=0;
    m_iNumberOfBytesRecorded = 0;
    m_secondsRecorded=0;
    m_dfSilence = false;
    m_dfCounter=0;
    m_split_size = getFileSplitSize();
    m_split_time = getFileSplitSeconds();
    if (m_split_time < INT_MAX) {
        qDebug() << "Split time is:" << m_split_time;
    }
    else {
        qDebug() << "Split size is:" << m_split_size;
    }

    m_iNumberSplits = 1;
    // Append file extension.
    QString date_time_str = formatDateTimeForFilename(QDateTime::currentDateTime());
    m_recordingFile = QString("%1.%2")
                              .arg(date_time_str, fileExtension);

    // Storing the absolutePath of the recording file without file extension.
    m_recording_base_file = getRecordingDir();
    m_recording_base_file.append("/").append(date_time_str);
    // Appending file extension to get the filelocation.
    m_recordingLocation = m_recording_base_file + QChar('.') + fileExtension;
    m_pConfig->set(ConfigKey(RECORDING_PREF_KEY, "Path"), m_recordingLocation);
    m_pConfig->set(ConfigKey(RECORDING_PREF_KEY, "CuePath"), ConfigValue(m_recording_base_file + QStringLiteral(".cue")));

    m_dateTimeBase = date_time_str;
    m_playedTracks.clear();
    m_mainTracker.clear();
    m_sidecarDue = false;
    m_pendingRename = PendingRename();
    m_recordingFileBases = QStringList{m_recording_base_file};
    m_recordingFileExtension = fileExtension;
    m_liveEvent.clear();
    m_liveStyle.clear();
    captureLiveSession();
    m_lastPlayedTick.start();
    m_recordingClock.start();
    m_playedTimer.start(kPlayedTickMillis);

    m_pCoRecStatus->set(RECORD_READY);
}

void RecordingManager::splitContinueRecording()
{
    if (m_iNumberSplits == 1) {
        // Split recordings have no tracklist: the one so far would stay behind
        // under the old name.
        QFile::remove(mixxx::settracklist::sidecarPath(m_recordingLocation));
    }
    ++m_iNumberSplits;
    m_secondsRecorded+=m_secondsRecordedSplit;

    m_iNumberOfBytesRecordedSplit = 0;
    m_secondsRecordedSplit=0;

    QString encodingType = m_pConfig->getValueString(ConfigKey(RECORDING_PREF_KEY, "Encoding"));
    QString fileExtension = EncoderFactory::getFactory()
                                    .getFormatFor(encodingType)
                                    .fileExtension;

    QString new_base_filename = m_recording_base_file + QStringLiteral("part") + QString::number(m_iNumberSplits);
    m_recordingLocation = new_base_filename + QChar('.') + fileExtension;
    m_recordingFileBases.append(new_base_filename);

    m_pConfig->set(ConfigKey(RECORDING_PREF_KEY, "Path"), m_recordingLocation);
    m_pConfig->set(ConfigKey(RECORDING_PREF_KEY, "CuePath"), ConfigValue(new_base_filename + QStringLiteral(".cue")));
    m_recordingFile = QFileInfo(m_recordingLocation).fileName();

    m_pCoRecStatus->set(RECORD_SPLIT_CONTINUE);
}

void RecordingManager::stopRecording() {
    if (m_pCoRecStatus->get() == RECORD_OFF) {
        // CP218: stopped already, the engine just hasn't closed the file yet
        // (up to a second). A second press must not throw away the name and
        // tracklist collected by the first.
        return;
    }
    qDebug() << "Recording stopped";
    if (m_bRecording) {
        prepareAutoRename();
    }
    m_pCoRecStatus->set(RECORD_OFF);
    m_recordingFile = "";
    m_recordingLocation = "";
    m_iNumberOfBytesRecorded = 0;
    m_secondsRecorded = 0;
}

void RecordingManager::setRecordingDir() {
    QDir recordDir(m_pConfig->getValueString(
        ConfigKey(RECORDING_PREF_KEY, "Directory")));
    // Note: the default ConfigKey for recordDir is set in DlgPrefRecord::DlgPrefRecord.

    if (!recordDir.exists()) {
        if (recordDir.mkpath(recordDir.absolutePath())) {
            qDebug() << "Created folder" << recordDir.absolutePath() << "for recordings";
        } else {
            // Using qt_error_string() since QDir has not yet a wrapper for error strings.
            // https://bugreports.qt.io/browse/QTBUG-1483
            qDebug() << "Failed to create folder" << recordDir.absolutePath()
                     << "for recordings:" << qt_error_string();
        }
    }
    m_recordingDir = recordDir.absolutePath();
    qDebug() << "Recordings folder set to" << m_recordingDir;
}

QString& RecordingManager::getRecordingDir() {
    // Update current recording dir from preferences.
    setRecordingDir();
    return m_recordingDir;
}

// Only called when recording is active.
void RecordingManager::slotDurationRecorded(quint64 duration) {
    if (m_secondsRecordedSplit != duration) {
        m_secondsRecordedSplit = duration;
        if (duration >= m_split_time) {
            qDebug() << "Splitting after " << duration << " seconds";
            // This will reuse the previous filename but append a suffix.
            splitContinueRecording();
        }
        emit durationRecorded(getRecordedDurationStr(m_secondsRecorded+m_secondsRecordedSplit));
    }
}

// Copy from the implementation in enginerecord.cpp
QString RecordingManager::getRecordedDurationStr(unsigned int duration) {
    return QStringLiteral("%1:%2")
            .arg(duration / 60, 2, 10, QChar('0'))  // minutes
            .arg(duration % 60, 2, 10, QChar('0')); // seconds
}

// Only called when recording is active.
void RecordingManager::slotBytesRecorded(int bytes) {
    // auto conversion to quint64
    m_iNumberOfBytesRecorded += bytes;
    m_iNumberOfBytesRecordedSplit += bytes;

    //Split before reaching the max size. m_split_size has some headroom, as
    //seen in the constant definitions in defs_recording.h. Also, note that
    //bytes are increased in the order of 10s of KBs each call.
    if (m_iNumberOfBytesRecordedSplit >= m_split_size) {
        qDebug() << "Splitting after " << m_iNumberOfBytesRecorded << " bytes written";
        // This will reuse the previous filename but append a suffix.
        splitContinueRecording();
    }
    emit bytesRecorded(m_iNumberOfBytesRecorded);

    // check for free space

    // we only check every 1 MB of data to minimize syscalls
    m_dfCounter -= bytes;

    if (m_dfCounter > 0) {
        return;
    }

    qint64 dfree = getFreeSpace();
    // reset counter
    m_dfCounter = 1024 * 1024;
    if (dfree == -1) {
        qDebug() << "can't determine free space";
        return;
    }
    if (dfree > MIN_DISK_FREE) {
        m_dfSilence = false;
    } else if (m_dfSilence != true) {
        // suppress further warnings until the situation has cleared
        m_dfSilence = true;
        // we run out of diskspace and should warn the user.
        // FIXME(poelzi) temporary display a error message. Replace this with Message Infrastructure when ready
        warnFreespace();
    }
}

void RecordingManager::warnFreespace() {
    qWarning() << "RecordingManager: less than 1 GiB free space";
    ErrorDialogProperties* props = ErrorDialogHandler::instance()->newDialogProperties();
    props->setType(DLG_WARNING);
    props->setTitle(tr("Low Disk Space Warning"));
    props->setText(tr("There is less than 1 GiB of usable space in the recording folder"));
    props->setKey("RecordingManager::warnFreespace");   // To prevent multiple windows for the same error

    props->addButton(QMessageBox::Ok);
    props->setDefaultButton(QMessageBox::Ok);
    props->setEscapeButton(QMessageBox::Ok);
    props->setModal(false);

    ErrorDialogHandler::instance()->requestErrorDialog(props);
}

void RecordingManager::slotIsRecording(bool isRecordingActive, bool error) {
    //qDebug() << "SlotIsRecording " << isRecording << error;

    // CP124: the engine has closed the file by now (it emits this after
    // closeFile()), so the recording is saved — rename it before the
    // Recordings view refreshes on isRecording(false).
    if (!isRecordingActive && !error && !m_pendingRename.location.isEmpty()) {
        performAutoRename();
    }
    m_pendingRename = PendingRename();

    // Notify the GUI controls, see dlgrecording.cpp.
    m_bRecording = isRecordingActive;
    emit isRecording(isRecordingActive);

    if (error) {
        ErrorDialogProperties* props = ErrorDialogHandler::instance()->newDialogProperties();
        props->setType(DLG_WARNING);
        props->setTitle(tr("Recording"));
        props->setText("<html>"+tr("Could not create audio file for recording!")
                       +"<p>"+tr("Ensure there is enough free disk space and you have write permission for the Recordings folder.")
                       +"<p>"+tr("You can change the location of the Recordings folder in Preferences -> Recording.")
                       +"</p></html>");
        ErrorDialogHandler::instance()->requestErrorDialog(props);
    }
}

int RecordingManager::accrueTrack(const TrackPointer& pTrack, qint64 elapsedMillis) {
    const TrackId id = pTrack->getId();
    const QString location = pTrack->getLocation();
    for (int i = 0; i < m_playedTracks.size(); ++i) {
        PlayedTrack& played = m_playedTracks[i];
        const bool sameTrack = played.id.isValid() && id.isValid()
                ? played.id == id
                : played.location == location;
        if (sameTrack) {
            // Tags may have been edited since.
            played.location = location;
            played.artist = pTrack->getArtist();
            played.title = pTrack->getTitle();
            if (played.playedMillis < kMinPlayedMillisForName &&
                    played.playedMillis + elapsedMillis >= kMinPlayedMillisForName) {
                m_sidecarDue = true;
            }
            played.playedMillis += elapsedMillis;
            return i;
        }
    }
    // Ordered by first audible appearance.
    const qint64 firstAudible = m_recordingClock.isValid()
            ? std::max<qint64>(0, m_recordingClock.elapsed() - elapsedMillis)
            : 0;
    m_playedTracks.append(PlayedTrack{id,
            location,
            pTrack->getArtist(),
            pTrack->getTitle(),
            elapsedMillis,
            firstAudible});
    if (elapsedMillis >= kMinPlayedMillisForName) {
        m_sidecarDue = true;
    }
    return static_cast<int>(m_playedTracks.size()) - 1;
}

void RecordingManager::slotPlayedTick() {
    if (m_pCoRecStatus->get() == RECORD_OFF || !m_lastPlayedTick.isValid()) {
        m_playedTimer.stop();
        return;
    }
    // Real elapsed time, the timer may fire late under load.
    const qint64 elapsed = std::clamp<qint64>(
            m_lastPlayedTick.restart(), 0, 5 * kPlayedTickMillis);
    const int numDecks = PlayerInfo::instance().numDecks();
    QList<maindeck::Level> levels;
    for (int i = 0; i < numDecks; ++i) {
        if (!m_deckLevels.isAudible(i)) {
            continue;
        }
        const TrackPointer pTrack =
                PlayerInfo::instance().getTrackInfo(PlayerManager::groupForDeck(i));
        if (pTrack) {
            levels.append(maindeck::Level{accrueTrack(pTrack, elapsed), m_deckLevels.level(i)});
        }
    }
    if (m_recordingClock.isValid()) {
        const qint64 now = m_recordingClock.elapsed();
        m_mainTracker.tick(levels, std::max<qint64>(0, now - elapsed), now);
    }
    if (m_sidecarDue) {
        m_sidecarDue = false;
        writeInterimSidecar();
    }
}

QList<mixxx::settracklist::Entry> RecordingManager::currentTracklist() const {
    QList<mixxx::settracklist::Entry> tracklist;
    for (int i = 0; i < m_playedTracks.size(); ++i) {
        const PlayedTrack& played = m_playedTracks[i];
        if (played.playedMillis < kMinPlayedMillisForName) {
            continue;
        }
        tracklist.append(mixxx::settracklist::Entry{played.location,
                played.artist,
                played.title,
                played.firstAudibleMillis,
                played.playedMillis,
                m_mainTracker.mainSince(i)});
    }
    return tracklist;
}

void RecordingManager::writeInterimSidecar() {
    // Split recordings have no tracklist, see prepareAutoRename().
    if (m_iNumberSplits > 1 || m_recordingLocation.isEmpty()) {
        return;
    }
    mixxx::settracklist::writeSidecar(m_recordingLocation, currentTracklist());
}

void RecordingManager::storeTracklist(const QString& finalLocation) {
    if (m_pendingRename.tracklist.isEmpty() ||
            !mixxx::settracklist::write(finalLocation, m_pendingRename.tracklist)) {
        return;
    }
    qInfo() << "Recording: tracklist of" << m_pendingRename.tracklist.size()
            << "tracks stored with" << QFileInfo(finalLocation).fileName();
    const QFileInfo interim(mixxx::settracklist::sidecarPath(m_pendingRename.location));
    const QFileInfo stored(mixxx::settracklist::sidecarPath(finalLocation));
    if (interim.exists() && stored.exists() && interim != stored) {
        QFile::remove(interim.filePath());
    }
}

void RecordingManager::prepareAutoRename() {
    slotPlayedTick();
    m_playedTimer.stop();
    m_lastPlayedTick.invalidate();
    m_recordingClock.invalidate();
    m_pendingRename = PendingRename();
    // CP203: a live session running at the end (or, if it already ended, at
    // the start) of the recording names it after the event, any length.
    captureLiveSession();
    if (!m_dateTimeBase.isEmpty()) {
        m_pendingRename.liveBase = recordingname::buildLiveBaseName(
                m_dateTimeBase, m_liveStyle, m_liveEvent);
        if (!m_pendingRename.liveBase.isEmpty()) {
            m_pendingRename.location = m_recordingLocation;
            m_pendingRename.fileBases = m_recordingFileBases;
            m_pendingRename.fileExtension = m_recordingFileExtension;
        }
    }
    if (m_iNumberSplits > 1 || m_dateTimeBase.isEmpty()) {
        // Split recordings are long sets; their part files keep their names.
        // (Their tracks are spread over the parts, so no tracklist either.)
        m_playedTracks.clear();
        m_mainTracker.clear();
        return;
    }
    QStringList titles;
    const QList<mixxx::settracklist::Entry> tracklist = currentTracklist();
    for (const auto& entry : tracklist) {
        const QString title = entry.title.trimmed().isEmpty()
                ? QFileInfo(entry.location).completeBaseName()
                : entry.title;
        if (!recordingname::camelCaseTitle(title).isEmpty()) {
            titles.append(title);
        }
    }
    m_playedTracks.clear();
    m_mainTracker.clear();
    qInfo() << "Recording: tracks played" << titles;
    if (tracklist.isEmpty()) {
        return;
    }
    m_pendingRename.location = m_recordingLocation;
    m_pendingRename.tracklist = tracklist;
    if (titles.isEmpty() || titles.size() > recordingname::kMaxTracksForAutoName) {
        return;
    }
    m_pendingRename.cueLocation = m_recording_base_file + QStringLiteral(".cue");
    m_pendingRename.dateTimeBase = m_dateTimeBase;
    m_pendingRename.titles = titles;
    m_pendingRename.zoukMode =
            ControlObject::get(ConfigKey(QStringLiteral("[Controls]"),
                    QStringLiteral("zouk_mode"))) > 0.0;
}

void RecordingManager::prepareForQuit() {
    // Status OFF = stopped a moment ago, m_pendingRename is waiting already.
    if (m_bRecording && m_pCoRecStatus->get() != RECORD_OFF) {
        prepareAutoRename();
        // The engine still writes the last bytes; no dialog while closing.
        m_dfSilence = true;
    }
}

void RecordingManager::finishForQuit() {
    if (!m_pendingRename.location.isEmpty()) {
        performAutoRename();
        m_pendingRename = PendingRename();
    }
}

void RecordingManager::performAutoRename() {
    if (!m_pendingRename.liveBase.isEmpty()) {
        storeTracklist(renameLiveRecording());
        return;
    }
    const QFileInfo oldInfo(m_pendingRename.location);
    if (!oldInfo.exists()) {
        qWarning() << "Recording: auto-rename skipped, file not found"
                   << m_pendingRename.location;
        return;
    }
    // CP130: the tracklist goes with the file under its final name.
    storeTracklist(renameRecording(oldInfo));
}

QString RecordingManager::renameRecording(const QFileInfo& oldInfo) {
    if (m_pendingRename.titles.isEmpty()) {
        return oldInfo.absoluteFilePath();
    }
    const QString base = recordingname::buildBaseName(m_pendingRename.dateTimeBase,
            m_pendingRename.zoukMode,
            m_pendingRename.titles);
    const QDir dir = oldInfo.absoluteDir();
    const QString suffix = oldInfo.suffix();
    QString newBase = base;
    for (int i = 2; QFileInfo::exists(dir.filePath(newBase + QChar('.') + suffix)); ++i) {
        newBase = base + QChar('_') + QString::number(i);
    }
    const QString newLocation = dir.filePath(newBase + QChar('.') + suffix);
    if (!QFile::rename(oldInfo.absoluteFilePath(), newLocation)) {
        // The recording itself is saved either way; only the name stays.
        qWarning() << "Recording: auto-rename failed, keeping"
                   << oldInfo.absoluteFilePath();
        return oldInfo.absoluteFilePath();
    }
    qInfo() << "Recording: renamed" << oldInfo.fileName() << "->"
            << QFileInfo(newLocation).fileName();
    m_pConfig->set(ConfigKey(RECORDING_PREF_KEY, "Path"), newLocation);
    if (QFileInfo::exists(m_pendingRename.cueLocation)) {
        const QString newCue = dir.filePath(newBase + QStringLiteral(".cue"));
        if (!QFileInfo::exists(newCue) &&
                QFile::rename(m_pendingRename.cueLocation, newCue)) {
            m_pConfig->set(ConfigKey(RECORDING_PREF_KEY, "CuePath"), ConfigValue(newCue));
        }
    }
    return newLocation;
}

void RecordingManager::captureLiveSession() {
    const CrowdRatingSession* pSession = CrowdRatingSession::instance();
    if (pSession && pSession->isActive()) {
        m_liveEvent = pSession->eventName();
        m_liveStyle = pSession->style();
    }
}

QString RecordingManager::renameLiveRecording() {
    const QStringList& bases = m_pendingRename.fileBases;
    const QString ext = QChar('.') + m_pendingRename.fileExtension;
    if (bases.isEmpty()) {
        return m_pendingRename.location;
    }
    const QDir dir = QFileInfo(bases.first() + ext).absoluteDir();
    // Part 1 = <base>, part n = <base>_part<n>, like Mixxx's own split names.
    const auto target = [&dir](const QString& base, int index, const QString& suffix) {
        if (index == 0) {
            return dir.filePath(base + suffix);
        }
        return dir.filePath(
                base + QStringLiteral("_part") + QString::number(index + 1) + suffix);
    };
    const auto taken = [&](const QString& base) {
        for (int i = 0; i < bases.size(); ++i) {
            if (QFileInfo::exists(target(base, i, ext))) {
                return true;
            }
        }
        return false;
    };
    QString newBase = m_pendingRename.liveBase;
    for (int n = 2; taken(newBase); ++n) {
        newBase = m_pendingRename.liveBase + QChar('_') + QString::number(n);
    }
    QString firstLocation = bases.first() + ext;
    for (int i = 0; i < bases.size(); ++i) {
        const QString oldLocation = bases.at(i) + ext;
        if (!QFileInfo::exists(oldLocation)) {
            qWarning() << "Recording: live rename skipped, file not found" << oldLocation;
            continue;
        }
        const QString newLocation = target(newBase, i, ext);
        if (!QFile::rename(oldLocation, newLocation)) {
            // The recording itself is saved either way; only the name stays.
            qWarning() << "Recording: live rename failed, keeping" << oldLocation;
            continue;
        }
        qInfo() << "Recording: renamed" << QFileInfo(oldLocation).fileName() << "->"
                << QFileInfo(newLocation).fileName();
        if (i == 0) {
            firstLocation = newLocation;
        }
        m_pConfig->set(ConfigKey(RECORDING_PREF_KEY, "Path"), newLocation);
        const QString oldCue = bases.at(i) + QStringLiteral(".cue");
        const QString newCue = target(newBase, i, QStringLiteral(".cue"));
        if (QFileInfo::exists(oldCue) && !QFileInfo::exists(newCue) &&
                QFile::rename(oldCue, newCue)) {
            m_pConfig->set(ConfigKey(RECORDING_PREF_KEY, "CuePath"), ConfigValue(newCue));
        }
    }
    return firstLocation;
}

bool RecordingManager::isRecordingActive() const {
    return m_bRecording;
}

const QString& RecordingManager::getRecordingFile() const {
    return m_recordingFile;
}

const QString& RecordingManager::getRecordingLocation() const {
    return m_recordingLocation;
}

quint64 RecordingManager::getFileSplitSize() {
    QString fileSizeStr = m_pConfig->getValueString(ConfigKey(RECORDING_PREF_KEY, "FileSize"));
    if (fileSizeStr == SPLIT_650MB) {
        return SIZE_650MB;
    } else if (fileSizeStr == SPLIT_700MB) {
        return SIZE_700MB;
    } else if (fileSizeStr == SPLIT_1024MB) {
        return SIZE_1GB;
    } else if (fileSizeStr == SPLIT_2048MB) {
        return SIZE_2GB;
    } else if (fileSizeStr == SPLIT_4096MB) {
        return SIZE_4GB;
    } else if (fileSizeStr == SPLIT_60MIN) {
        return SIZE_4GB; //Ignore size limit. use time limit
    } else if (fileSizeStr == SPLIT_74MIN) {
        return SIZE_4GB; //Ignore size limit. use time limit
    } else if (fileSizeStr == SPLIT_80MIN) {
        return SIZE_4GB; //Ignore size limit. use time limit
    } else if (fileSizeStr == SPLIT_120MIN) {
        return SIZE_4GB; //Ignore size limit. use time limit
    } else {
        return SIZE_4GB; // default
    }
}

unsigned int RecordingManager::getFileSplitSeconds() {
    QString fileSizeStr = m_pConfig->getValueString(ConfigKey(RECORDING_PREF_KEY, "FileSize"));
    if (fileSizeStr == SPLIT_60MIN) {
        return 60*60;
    } else if (fileSizeStr == SPLIT_74MIN) {
        return 74*60;
    } else if (fileSizeStr == SPLIT_80MIN) {
        return 80*60;
    } else if (fileSizeStr == SPLIT_120MIN) {
        return 120*60;
    } else { // Do not limit by time for the rest.
        return INT_MAX;
    }
}
