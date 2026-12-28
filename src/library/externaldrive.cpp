#include "library/externaldrive.h"

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMessageBox>
#include <QPushButton>
#include <QSaveFile>
#include <QStorageInfo>
#include <QUuid>
#include <QtConcurrentRun>

#include "control/controlpushbutton.h"
#include "library/library_prefs.h"
#include "moc_externaldrive.cpp"

using namespace mixxx::externaldrive;
using mixxx::library::prefs::kExternalDriveFolderConfigKey;
using mixxx::library::prefs::kExternalDriveIdConfigKey;
using mixxx::library::prefs::kExternalDriveModeConfigKey;

namespace {

const QString kIdKey = QStringLiteral("id");
const QString kMusicFolderKey = QStringLiteral("music_folder");

constexpr int kVolumesChangedDelayMillis = 500;

QString s_musicPathInUse;

QString markerPath(const QString& rootPath) {
    return withSlash(rootPath) + kMarkerFileName;
}

QList<Volume> mountedVolumes() {
    const QString systemRoot = QStorageInfo::root().rootPath();
    QList<Volume> volumes;
    const auto storages = QStorageInfo::mountedVolumes();
    for (const QStorageInfo& storage : storages) {
        if (storage.isValid() && storage.isReady()) {
            volumes.append(Volume{storage.rootPath(), storage.rootPath() == systemRoot});
        }
    }
    return volumes;
}

QString pickFolder(const QString& startFolder) {
    return QFileDialog::getExistingDirectory(QApplication::activeWindow(),
            ExternalDrive::tr("Folder with your music on the external drive"),
            startFolder,
            QFileDialog::ShowDirsOnly);
}

bool askChooseOther(const QString& knownFolder) {
    QMessageBox box(QMessageBox::Question,
            ExternalDrive::tr("External drive"),
            ExternalDrive::tr("The external drive isn't plugged in (last seen: %1).")
                    .arg(QDir::toNativeSeparators(knownFolder)),
            QMessageBox::NoButton,
            QApplication::activeWindow());
    auto* pChoose = box.addButton(
            ExternalDrive::tr("Choose Folder..."), QMessageBox::ActionRole);
    auto* pLater = box.addButton(ExternalDrive::tr("Not Now"), QMessageBox::RejectRole);
    box.setDefaultButton(pLater);
    box.exec();
    return box.clickedButton() == pChoose;
}

void showError(const QString& text) {
    QMessageBox::warning(
            QApplication::activeWindow(), ExternalDrive::tr("External drive"), text);
}

} // namespace

namespace mixxx::externaldrive {

const QString kMarkerFileName = QStringLiteral("andy_stem_drive.json");

QString withSlash(const QString& path) {
    return path.endsWith(QChar('/')) ? path : path + QChar('/');
}

bool isSameOrInside(const QString& path, const QString& directory) {
    return withSlash(path).startsWith(withSlash(directory), kPathCase);
}

void setMusicPathInUse(const QString& musicPath) {
    s_musicPathInUse = musicPath;
}

bool isOnDriveInUse(const QString& location) {
    if (s_musicPathInUse.isEmpty()) {
        return false;
    }
    // The track tables cache the location with native separators, on Windows "\\".
    QString path = location;
    path.replace(QChar('\\'), QChar('/'));
    return isSameOrInside(path, s_musicPathInUse);
}

std::optional<Marker> readMarker(const QString& rootPath) {
    QFile file(markerPath(rootPath));
    if (!file.open(QIODevice::ReadOnly)) {
        return std::nullopt;
    }
    // Ours has two short lines, anything big is something else.
    const QJsonObject json = QJsonDocument::fromJson(file.read(64 * 1024)).object();
    Marker marker;
    marker.id = json.value(kIdKey).toString();
    if (marker.id.isEmpty()) {
        return std::nullopt;
    }
    const QString folder = json.value(kMusicFolderKey).toString();
    if (!folder.isEmpty()) {
        marker.musicFolder = QDir::cleanPath(folder);
        if (marker.musicFolder == QStringLiteral(".")) {
            marker.musicFolder.clear();
        }
        if (marker.musicFolder == QStringLiteral("..") ||
                marker.musicFolder.startsWith(QStringLiteral("../")) ||
                marker.musicFolder.startsWith(QChar('/')) ||
                marker.musicFolder.contains(QChar(':'))) {
            return std::nullopt;
        }
    }
    return marker;
}

bool writeMarker(const QString& rootPath, const Marker& marker) {
    QSaveFile file(markerPath(rootPath));
    if (!file.open(QIODevice::WriteOnly)) {
        return false;
    }
    const QJsonObject json{{kIdKey, marker.id}, {kMusicFolderKey, marker.musicFolder}};
    file.write(QJsonDocument(json).toJson());
    return file.commit();
}

Drive findDrive(const QList<Volume>& volumes,
        const QString& knownId,
        const QString& knownFolder) {
    Drive other;
    for (const Volume& volume : volumes) {
        if (volume.isSystem) {
            continue;
        }
        const auto marker = readMarker(volume.rootPath);
        if (!marker) {
            continue;
        }
        const QString musicPath = marker->musicFolder.isEmpty()
                ? volume.rootPath
                : withSlash(volume.rootPath) + marker->musicFolder;
        if (!QFileInfo(musicPath).isDir()) {
            continue;
        }
        const Drive drive{marker->id, musicPath};
        if (drive.id == knownId) {
            return drive;
        }
        if (!other.isFound()) {
            other = drive;
        }
    }
    if (!other.isFound() && knownId.isEmpty() && !knownFolder.isEmpty() &&
            QFileInfo(knownFolder).isDir()) {
        return Drive{QString(), knownFolder};
    }
    return other;
}

SetupResult setUpDrive(const QList<Volume>& volumes,
        const QStringList& musicDirs,
        const QString& folder) {
    const QString path = QDir::cleanPath(folder);
    if (!QFileInfo(path).isDir()) {
        return {{}, ExternalDrive::tr("This folder doesn't exist.")};
    }
    for (const QString& musicDir : musicDirs) {
        const QString dir = QDir::cleanPath(musicDir);
        if (isSameOrInside(path, dir) || isSameOrInside(dir, path)) {
            return {{}, ExternalDrive::tr("This is your music folder on the laptop.")};
        }
    }
    // The longest root wins: a drive can be mounted inside another one.
    Volume volume;
    for (const Volume& candidate : volumes) {
        if (isSameOrInside(path, candidate.rootPath) &&
                candidate.rootPath.size() > volume.rootPath.size()) {
            volume = candidate;
        }
    }
    if (volume.rootPath.isEmpty() || volume.isSystem) {
        return {{}, ExternalDrive::tr("This folder isn't on an external drive.")};
    }

    const auto existing = readMarker(volume.rootPath);
    Marker marker;
    marker.id = existing ? existing->id : QUuid::createUuid().toString(QUuid::WithoutBraces);
    marker.musicFolder = path.mid(withSlash(volume.rootPath).size());
    if (!writeMarker(volume.rootPath, marker)) {
        qWarning() << "CP234 external drive: can't write the marker file on" << volume.rootPath;
        marker.id.clear(); // found by its path from now on
    }
    return {Drive{marker.id, path}, {}};
}

} // namespace mixxx::externaldrive

ExternalDrive::ExternalDrive(UserSettingsPointer pConfig,
        std::function<QStringList()> musicDirs,
        QObject* parent)
        : QObject(parent),
          m_pConfig(std::move(pConfig)),
          m_pMode(std::make_unique<ControlPushButton>(kExternalDriveModeConfigKey)),
          m_hooks{mountedVolumes,
                  pickFolder,
                  askChooseOther,
                  showError,
                  std::move(musicDirs)} {
    m_pMode->setButtonMode(mixxx::control::ButtonMode::Toggle);
    m_pMode->set(m_pConfig->getValue(kExternalDriveModeConfigKey, false) ? 1.0 : 0.0);
    connect(m_pMode.get(),
            &ControlObject::valueChanged,
            this,
            &ExternalDrive::slotModeChanged);
    m_volumesChangedTimer.setSingleShot(true);
    m_volumesChangedTimer.setInterval(kVolumesChangedDelayMillis);
    connect(&m_volumesChangedTimer, &QTimer::timeout, this, &ExternalDrive::slotLookAgain);
}

ExternalDrive::~ExternalDrive() = default;

bool ExternalDrive::isOn() const {
    return m_pMode->toBool();
}

QString ExternalDrive::knownId() const {
    return m_pConfig->getValueString(kExternalDriveIdConfigKey);
}

QString ExternalDrive::knownFolder() const {
    return m_pConfig->getValueString(kExternalDriveFolderConfigKey);
}

QString ExternalDrive::statusText() const {
    if (m_searching) {
        return tr("Looking for the drive...");
    }
    if (m_drive.isFound()) {
        return tr("Found: %1").arg(QDir::toNativeSeparators(m_drive.musicPath));
    }
    if (knownFolder().isEmpty()) {
        return tr("No drive chosen yet");
    }
    const QString lastSeen = QDir::toNativeSeparators(knownFolder());
    return isOn() ? tr("Not plugged in (last seen: %1)").arg(lastSeen)
                  : tr("Off (last seen: %1)").arg(lastSeen);
}

void ExternalDrive::start() {
    if (isOn()) {
        search(Reason::Start);
    } else {
        // The library hides what is only on the drive.
        emit changed();
    }
}

void ExternalDrive::volumesChanged() {
    if (isOn()) {
        m_volumesChangedTimer.start();
    }
}

void ExternalDrive::slotLookAgain() {
    if (!isOn()) {
        return;
    }
    if (m_searching) {
        // That search may have been too early, and its question must not get lost.
        m_volumesChangedTimer.start();
        return;
    }
    search(Reason::VolumesChanged);
}

void ExternalDrive::slotModeChanged(double value) {
    const bool on = value > 0.0;
    m_pConfig->setValue(kExternalDriveModeConfigKey, on);
    qInfo() << "CP234 external drive mode" << (on ? "on" : "off");
    if (on) {
        search(Reason::Switch);
        return;
    }
    ++m_generation;
    m_searching = false;
    m_drive = {};
    emit changed();
}

void ExternalDrive::setMode(bool on) {
    if (isOn() == on) {
        return;
    }
    // Our own set() doesn't come back as valueChanged()
    m_pMode->set(on ? 1.0 : 0.0);
    m_pConfig->setValue(kExternalDriveModeConfigKey, on);
}

void ExternalDrive::search(Reason reason) {
    const int generation = ++m_generation;
    m_searching = true;
    emit changed();
    auto* pWatcher = new QFutureWatcher<Drive>(this);
    connect(pWatcher,
            &QFutureWatcher<Drive>::finished,
            this,
            [this, pWatcher, generation, reason] {
                pWatcher->deleteLater();
                if (generation == m_generation) {
                    searchFinished(pWatcher->result(), reason);
                }
            });
    pWatcher->setFuture(QtConcurrent::run(
            [volumes = m_hooks.volumes, id = knownId(), folder = knownFolder()] {
                return findDrive(volumes(), id, folder);
            }));
}

void ExternalDrive::searchFinished(const Drive& drive, Reason reason) {
    m_searching = false;
    const bool wasFound = m_drive.isFound();
    if (drive.isFound()) {
        if (drive.id == m_drive.id && drive.musicPath == m_drive.musicPath) {
            emit changed(); // some other drive came or went
        } else {
            useDrive(drive);
        }
        return;
    }
    m_drive = {};
    emit changed();
    const QString folder = knownFolder();
    if (reason == Reason::VolumesChanged) {
        if (wasFound) {
            qInfo() << "CP235 external drive: unplugged";
            emit message(tr("External drive unplugged"), true);
        }
        return;
    }
    if (reason == Reason::Start) {
        qInfo() << "CP234 external drive: not plugged in";
        emit message(tr("External drive isn't plugged in"), true);
        return;
    }
    if (folder.isEmpty() || m_hooks.askChooseOther(folder)) {
        chooseFolder();
    }
}

void ExternalDrive::chooseFolder() {
    const QString folder = m_hooks.pickFolder(knownFolder());
    if (folder.isEmpty()) {
        if (knownFolder().isEmpty() && isOn()) {
            // Nothing to look for, so the switch must not claim to be on.
            setMode(false);
            emit changed();
        }
        return;
    }
    const int generation = ++m_generation;
    m_searching = true;
    emit changed();
    auto* pWatcher = new QFutureWatcher<SetupResult>(this);
    connect(pWatcher,
            &QFutureWatcher<SetupResult>::finished,
            this,
            [this, pWatcher, generation] {
                pWatcher->deleteLater();
                if (generation == m_generation) {
                    setupFinished(pWatcher->result());
                }
            });
    pWatcher->setFuture(QtConcurrent::run(
            [volumes = m_hooks.volumes, musicDirs = m_hooks.musicDirs(), folder] {
                return setUpDrive(volumes(), musicDirs, folder);
            }));
}

void ExternalDrive::setupFinished(const SetupResult& result) {
    m_searching = false;
    if (result.error.isEmpty()) {
        setMode(true);
        useDrive(result.drive);
        return;
    }
    // A drive that was in use before stays in use.
    if (knownFolder().isEmpty()) {
        setMode(false);
    }
    emit changed();
    m_hooks.showError(result.error);
}

void ExternalDrive::useDrive(const Drive& drive) {
    m_drive = drive;
    m_pConfig->setValue(kExternalDriveIdConfigKey, drive.id);
    m_pConfig->setValue(kExternalDriveFolderConfigKey, drive.musicPath);
    qInfo() << "CP234 external drive:" << drive.musicPath << "id" << drive.id;
    emit changed();
    emit message(tr("External drive: %1").arg(QDir::toNativeSeparators(drive.musicPath)), false);
}
