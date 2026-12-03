#pragma once

#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QStringList>

#include "preferences/usersettings.h"

class QDialog;
class QFile;
class QLabel;
class QMenu;
class QMenuBar;
class QNetworkAccessManager;
class QNetworkReply;
class QProgressBar;
class QPushButton;
class TrackCollectionManager;

namespace boxsync {
/// Audit 2026-11-27 F1: where a file the box offers may be written. Returns the
/// local path for `relpath` only if it is a plain relative path to an audio file
/// (mp3, flac, m4a, wav, ogg, opus, aiff/aif) that stays strictly inside
/// `libraryRoot`; otherwise an empty string, and the file is neither downloaded
/// nor tagged. A fake or compromised box must not be able to place a file
/// anywhere else in the Windows account (e.g. "../../AppData/.../Startup/x.cmd").
/// Rejected: names starting with '.' ("..", ".", hidden), dots-or-spaces-only
/// and empty segments, a leading "/", backslashes, ':' (drive letters, NTFS streams).
QString localPathInside(const QString& libraryRoot, const QString& relpath);

/// CP152: library_root as written in a boxsync.json object: '/' separators, no
/// trailing '/'. Empty if unset.
QString libraryRootOf(const QJsonObject& config);

/// CP152: library_root of <settingsPath>/boxsync.json, empty if the file is missing
/// or has none. For outbox entries (tag edits made in Mixxx).
QString configuredLibraryRoot(const QString& settingsPath);

/// CP152: the box relpath of a local file: `location` relative to `libraryRoot`,
/// '/' separators; empty if it is not strictly inside (or not a path
/// localPathInside() would accept back). Case-insensitive prefix on Windows.
QString relpathOf(const QString& libraryRoot, const QString& location);
} // namespace boxsync

/// andy-custom CP134 (IDEA-21): pull Andy's tags (and new songs) from the tag
/// database on his box at startup.
///
/// Off unless <settings>/boxsync.json exists — box addresses + token live ONLY
/// in that local file, never in code (public repo):
///   {"urls": ["http://<tailscale>:<port>", "http://<lan>:<port>"],
///    "token": "...", "library_root": "C:/Users/<you>/Music/Library"}
/// Put the Tailscale address first: it is encrypted and authenticated, while
/// the plain-HTTP LAN address would hand the token to whatever device has that
/// address on a foreign network (audit 2026-11-27, F2).
///
/// Startup: tries each URL once (in order), then pages /api/changes since the
/// last synced revision and
///  - writes comment / grouping / composer of every changed song into the
///    Mixxx library rows of its files that exist locally (box wins; an empty
///    box value never clears a local one),
///  - after asking ("N new songs, X GB — Download / Not now"; Not now = offered
///    again next sync) downloads files that don't exist locally into library_root (never
///    overwrites: written as *.boxsync-part, renamed only if the size matches
///    and the target still doesn't exist),
///  - CP136 (B6b): scans library_root (audio files only, nothing outside it),
///    asks the box which relpaths it lacks (POST /api/missing) and, after asking
///    ("N new files on this computer, X GB — Upload / Not now"), uploads them
///    (PUT /api/upload). The box never overwrites and drops files whose audio it
///    already has elsewhere in the library.
///  - CP145 (IDEA-25): pulls the side files the box lists (GET /api/sidefiles) when
///    their sha256 differs: similarity.sqlite (next to the music, where the
///    similarity index looks) and search_tags.txt (settings dir). Verified, then
///    swapped in; a file Windows keeps locked is parked as *.boxsync-new and
///    swapped at the next start. Both take effect after a Mixxx restart.
///  - CP145 (IDEA-23): uploads a consistent snapshot of mixxxdb.sqlite
///    (VACUUM INTO) to the box archive (PUT /api/mixxxdb; the box keeps it only
///    if it changed). Andy 2026-11-24: ONLY as part of a sync he starts himself.
/// A dialog shows progress ("Run in background" hides it); the "Box" menu
/// shows the state and offers "Sync with box now" (= retry).
/// Sync state: <settings>/boxsync_state.json ({"last_rev": N}).
class BoxSync : public QObject {
    Q_OBJECT
  public:
    BoxSync(TrackCollectionManager* pTrackCollectionManager,
            UserSettingsPointer pConfig,
            QWidget* pParentWindow);
    ~BoxSync() override;

    bool isConfigured() const;
    /// Safe to call repeatedly (same menu bar → no-op).
    void attachToMenuBar(QMenuBar* pMenuBar);

  public slots:
    /// Starts a sync (or just shows the dialog if one is running).
    void start();
    /// Startup sync: the dialog only appears when something needs Andy
    /// (a question, an error, or actual changes) — a zero-change sync stays invisible.
    void startAutomatic();
    void showDialog();

  private:
    enum class State {
        Idle,
        Connecting,
        Fetching,
        Applying,
        AwaitingConsent, // tags done, new songs found — waiting for "Download"
        Downloading,
        CheckingUploads,       // scanning library_root + asking the box what it lacks
        AwaitingUploadConsent, // waiting for "Upload"
        Uploading,
        SideFiles,  // CP145: checking/downloading similarity.sqlite + search_tags.txt
        BackingUp,  // CP145: Mixxx DB snapshot → box archive
        Done,
        Unreachable,
        Failed,
    };
    struct Download {
        int fileId;
        QString localPath;
        qint64 size;
        QJsonObject song;
        qint64 songRev;
    };
    struct Upload {
        QString relpath;
        QString localPath;
        qint64 size;
    };
    struct SideFile {
        QString name;
        QString localPath;
        QByteArray sha256; // hex, lower case
        qint64 size;
    };

    bool loadConfig();
    void loadState();
    void saveState(qint64 lastRev);
    void tryNextUrl();
    void fetchChanges(qint64 since);
    void applyBatch();
    /// Returns true if the Mixxx row changed.
    bool applySongToLocalFile(const QJsonObject& song, const QString& localPath);
    void downloadNext();
    void acceptDownloads(); // also "Upload" in AwaitingUploadConsent
    void startUploadCheck();
    void uploadNext();
    void onSecondaryButton(); // "Run in background" / "Close" / "Not now"
    void finish();
    // CP145: run once per sync between the uploads and the summary.
    void startSideFiles();
    void downloadSideFileNext();
    void backupDatabase();
    QString sideFileLocalPath(const QString& name, const QString& target) const;
    /// Swaps in side files parked as *.boxsync-new by an earlier sync (locked then).
    void applyPendingSideFiles();
    void setState(State state, const QString& message);
    void updateUi();
    void ensureDialog();

    TrackCollectionManager* const m_pTrackCollectionManager;
    const UserSettingsPointer m_pConfig;
    QPointer<QWidget> m_pParentWindow;
    QNetworkAccessManager* m_pNetwork;

    // config
    QStringList m_urls;
    QByteArray m_token;
    QString m_libraryRoot;
    // CP152: songs with tag edits still in the outbox (normalized paths): the pull
    // leaves their Mixxx rows alone until the edits are pushed and confirmed.
    QSet<QString> m_pendingEditPaths;

    // run state
    State m_state;
    QString m_message;
    int m_urlIndex;
    bool m_sawUnauthorized;
    bool m_quiet = false; // automatic sync: dialog hidden until there is something to show
    QString m_baseUrl;
    qint64 m_lastRev;
    qint64 m_serverRev;
    qint64 m_minFailedRev; // songs at/after this rev must be re-sent next time
    QList<QJsonObject> m_songs;
    int m_applyIndex;
    QList<Download> m_downloads;
    int m_downloadIndex;
    QPointer<QNetworkReply> m_pDownloadReply;
    QFile* m_pDownloadFile;
    int m_updatedTracks;
    int m_downloaded;
    int m_skippedExisting;
    int m_failedDownloads;
    int m_declinedDownloads;
    QList<Upload> m_uploads;
    int m_uploadIndex;
    QPointer<QNetworkReply> m_pUploadReply;
    QFile* m_pUploadFile;
    int m_uploaded;
    int m_uploadDuplicates;
    int m_uploadExisting;
    int m_failedUploads;
    int m_declinedUploads;
    bool m_extrasDone = false;
    QList<SideFile> m_sideFiles;
    int m_sideFileIndex = 0;
    QStringList m_sideFilesUpdated;
    QStringList m_sideFilesParked; // replaced at the next start
    int m_failedSideFiles = 0;
    QString m_backupResult; // summary line for the DB backup (empty = not tried)
    bool m_backupFailed = false;

    // ui
    QPointer<QDialog> m_pDialog;
    QPointer<QLabel> m_pStatusLabel;
    QPointer<QLabel> m_pDetailLabel;
    QPointer<QProgressBar> m_pProgress;
    QPointer<QPushButton> m_pBackgroundButton;
    QPointer<QPushButton> m_pRetryButton;
    QPointer<QPushButton> m_pDownloadButton;
    QPointer<QMenuBar> m_pMenuBar;
    QPointer<QMenu> m_pMenu;
};
