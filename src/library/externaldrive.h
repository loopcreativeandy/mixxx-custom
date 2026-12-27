#pragma once

#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <functional>
#include <memory>
#include <optional>
#include <utility>

#include "preferences/usersettings.h"

class ControlPushButton;

/// andy-custom CP234 (external drive, step 1): stems can also live on an external
/// drive that mirrors the music folder. Windows may give the drive another letter
/// every time, so a small marker file at its root says which drive it is and
/// which of its folders holds the music.
namespace mixxx::externaldrive {

extern const QString kMarkerFileName;

#ifdef Q_OS_WIN
constexpr Qt::CaseSensitivity kPathCase = Qt::CaseInsensitive;
#else
constexpr Qt::CaseSensitivity kPathCase = Qt::CaseSensitive;
#endif

QString withSlash(const QString& path);
bool isSameOrInside(const QString& path, const QString& directory);

/// CP237: the music folder on the drive that is in use, empty = none. For the drive
/// icon in the track tables, GUI thread only.
void setMusicPathInUse(const QString& musicPath);
bool isOnDriveInUse(const QString& location);

/// What the marker file says.
struct Marker {
    QString id;
    /// Relative to the root of the drive, '/' separators, empty = the root itself.
    QString musicFolder;
};

/// A mounted drive or partition.
struct Volume {
    QString rootPath;
    /// The one the operating system runs from, never the external drive.
    bool isSystem = false;
};

/// The external drive, if it is there.
struct Drive {
    QString id;
    QString musicPath;

    bool isFound() const {
        return !musicPath.isEmpty();
    }
};

/// Nothing if there is no marker file, or none that makes sense: a folder
/// pointing outside of the drive is refused.
std::optional<Marker> readMarker(const QString& rootPath);
bool writeMarker(const QString& rootPath, const Marker& marker);

/// Looks for the marker on all volumes. The drive with knownId wins, otherwise
/// the first one with a marker. knownFolder only counts for a drive that could
/// not get a marker (write-protected), i.e. while knownId is empty.
Drive findDrive(const QList<Volume>& volumes,
        const QString& knownId,
        const QString& knownFolder);

struct SetupResult {
    Drive drive;
    /// Why the folder can't be used, empty if it can.
    QString error;
};

/// Makes the drive that holds `folder` the external drive: checks the folder and
/// writes the marker. A drive that already has a marker keeps its id.
SetupResult setUpDrive(const QList<Volume>& volumes,
        const QStringList& musicDirs,
        const QString& folder);

} // namespace mixxx::externaldrive

/// The "External drive" switch ([Library],external_drive_mode, remembered) and the
/// search behind it. Searching happens in the background, a sleeping drive or an
/// unreachable network drive must not freeze the window. Questions are only asked
/// after Andy did something, never at startup.
class ExternalDrive : public QObject {
    Q_OBJECT
  public:
    /// The window's side, replaced in tests.
    struct Hooks {
        std::function<QList<mixxx::externaldrive::Volume>()> volumes;
        /// Folder picker, empty = cancelled.
        std::function<QString(const QString& startFolder)> pickFolder;
        /// The known drive isn't plugged in: true = choose another folder.
        std::function<bool(const QString& knownFolder)> askChooseOther;
        /// The chosen folder can't be used.
        std::function<void(const QString& text)> showError;
        std::function<QStringList()> musicDirs;
    };

    ExternalDrive(UserSettingsPointer pConfig,
            std::function<QStringList()> musicDirs,
            QObject* parent = nullptr);
    ~ExternalDrive() override;

    void setHooks(Hooks hooks) {
        m_hooks = std::move(hooks);
    }

    /// Looks for the drive if the switch was left on. Call once the window is there.
    void start();

    /// CP235: a drive was plugged in or out. Windows reports that several times in a
    /// row, one look shortly after the last report is enough.
    void volumesChanged();

    /// CP235: what the library has to say about the drive.
    void say(const QString& text, bool isProblem) {
        emit message(text, isProblem);
    }

    bool isOn() const;
    bool isSearching() const {
        return m_searching;
    }
    /// Not found while the switch is off or the drive isn't there.
    const mixxx::externaldrive::Drive& drive() const {
        return m_drive;
    }
    /// One line for the preferences.
    QString statusText() const;

  public slots:
    /// Folder picker, then use that drive. Switches the mode on.
    void chooseFolder();

  signals:
    /// Found, gone, switched on or off, search started or ended.
    void changed();
    /// For the toast.
    void message(const QString& text, bool isProblem);

  private:
    enum class Reason {
        Start,
        Switch,
        VolumesChanged,
    };

    void slotModeChanged(double value);
    void slotLookAgain();
    void search(Reason reason);
    void searchFinished(const mixxx::externaldrive::Drive& drive, Reason reason);
    void setupFinished(const mixxx::externaldrive::SetupResult& result);
    void setMode(bool on);
    void useDrive(const mixxx::externaldrive::Drive& drive);
    QString knownId() const;
    QString knownFolder() const;

    const UserSettingsPointer m_pConfig;
    std::unique_ptr<ControlPushButton> m_pMode;
    Hooks m_hooks;
    mixxx::externaldrive::Drive m_drive;
    /// Results of an older search are dropped.
    int m_generation = 0;
    bool m_searching = false;
    QTimer m_volumesChangedTimer;
};
