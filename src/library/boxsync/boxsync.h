#pragma once

#include <QDateTime>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QStringList>
#include <functional>

#include "library/boxsync/ignored.h"
#include "library/boxsync/incoming.h"
#include "library/boxsync/moved.h"
#include "library/boxsync/replaced.h"
#include "preferences/usersettings.h"
#include "track/bargrid.h"
#include "track/track_decl.h"
#include "track/trackid.h"

class QCheckBox;
class QPlainTextEdit;
class QDialog;
class QFile;
class QLabel;
class QMenu;
class QMenuBar;
class QNetworkAccessManager;
class QNetworkReply;
class QProgressBar;
class QPushButton;
class QTreeWidget;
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

/// CP161: what the box must answer to
/// GET /api/hello?n=<nonceHex> = hex HMAC-SHA256(token, "tagdb-hello:" + nonceHex).
/// Mixxx sends the token only to a URL whose server gave this proof, so a device
/// answering at the box's LAN address or name on a venue network never sees it.
QByteArray helloProof(const QByteArray& token, const QByteArray& nonceHex);

/// CP152: library_root of <settingsPath>/boxsync.json, empty if the file is missing
/// or has none. For outbox entries (tag edits made in Mixxx).
QString configuredLibraryRoot(const QString& settingsPath);

/// CP152: the box relpath of a local file: `location` relative to `libraryRoot`,
/// '/' separators; empty if it is not strictly inside (or not a path
/// localPathInside() would accept back). Case-insensitive prefix on Windows.
QString relpathOf(const QString& libraryRoot, const QString& location);

/// CP153: an outbox entry as the box takes it (POST /api/edits): only the keys the
/// box knows (tagdb.EDIT_KEYS - it rejects an entry with any other key), so Mixxx's
/// own location / artist / title / source stay home. An empty relpath is filled in
/// from location. Empty object if the song has no relpath (outside library_root)
/// or no id.
QJsonObject wireEntry(const QJsonObject& outboxEntry, const QString& libraryRoot);

/// CP153: what the box answered for one push batch.
struct PushOutcome {
    QHash<QString, QJsonObject> confirmed; // id -> box result (status "confirmed")
    QHash<QString, QString> problems;      // id -> why it stays in the outbox
    QHash<QString, QStringList> warnings;  // id -> box warnings (energy conflicts, ...)
};

/// CP153: sorts the box's answer {"results": [{"id", "status", ...}]} for the ids that
/// were sent. Only status "confirmed" may leave the outbox; any other status, an
/// unparsable answer or a missing id is a problem (the entry is retried next sync).
/// Answers for ids that were not sent are ignored.
void collectPushResults(const QJsonObject& answer,
        const QStringList& sentIds,
        PushOutcome* pOutcome);

/// CP209 (Andy: "show the real error instead of HTTP 200"): why a push batch
/// failed, in words. httpStatus 0 = no answer at all; networkError is a
/// QNetworkReply::NetworkError. A 200 with a network error = the box took the
/// edits but its answer never arrived completely (the 2-minute transfer timeout).
QString pushErrorText(int httpStatus, int networkError, const QString& errorString);

/// CP169 (Andy 2026-12-05, note C2 "echoes"): the box revisions our own confirmed
/// edits made (result "rev" - the box only sends it when the song row changed).
QSet<qint64> ownRevsOf(const PushOutcome& outcome);

/// CP169: song ids whose FILES changed in an /api/changes answer
/// ("files": [{"song_id", ...}] - new FLAC, move, ...).
QSet<qint64> songIdsWithChangedFiles(const QJsonArray& files);

/// CP169: a changed song from /api/changes is our own push coming back (an echo)
/// when its rev is one of ours and none of its files changed. Whether its tags would
/// still change anything in Mixxx is checked by the caller on top.
bool isOwnRevEcho(const QJsonObject& song,
        const QSet<qint64>& ownRevs,
        const QSet<qint64>& fileChangedSongIds);

/// CP154 (TAG_IN_MIXXX_PLAN step 4, BPM/key Mixxx -> box, "Mixxx wins"): a song's
/// BPM (0 = none) and key (ID3v2 text like the box: "Am", "C#m", "Bb"; empty = none).
struct BpmKey {
    double bpm = 0;
    QString key;
};
using BpmKeyMap = QHash<QString, BpmKey>; // track location -> values

/// What changed in Mixxx since the baseline, per location: hasBpm / hasKey say which
/// field to send. A field counts only if Mixxx HAS a value now (a cleared BPM or key is
/// never sent) and it differs from the baseline (BPM by more than 0.001; a song missing
/// from the baseline = new, both fields). Sorted by location.
/// CP155 confidence (Andy 2026-12-04): a field that HAD a value in the baseline and now
/// has a different one = Andy adjusted it ("high": the box writes DB + MP3). A value
/// that is new (song new, or the field was empty) = Mixxx's analysis ("low": the box
/// keeps it in its DB only, as bpm_auto / key_auto, never in the MP3).
struct BpmKeyChange {
    QString location;
    BpmKey value;
    bool hasBpm = false;
    bool hasKey = false;
    bool bpmHigh = false;
    bool keyHigh = false;
};
QList<BpmKeyChange> bpmKeyChanges(const BpmKeyMap& baseline, const BpmKeyMap& current);

/// <settings>/track_edits/bpmkey_baseline.json: the BPM/key of every song as last
/// handed to the outbox. Missing file = first run: snapshot only, nothing is sent.
QString bpmKeyBaselinePath(const QString& settingsPath);
/// False if the file is missing or unreadable (*pMap untouched then).
bool readBpmKeyBaseline(const QString& settingsPath, BpmKeyMap* pMap);
/// Atomic (QSaveFile); false if not written.
bool writeBpmKeyBaseline(const QString& settingsPath, const BpmKeyMap& map);

/// One outbox entry carrying only the changed BPM and/or key (no tags), same shape as
/// trackedits::makeOutboxEntry (uuid id, location / artist / title for Mixxx).
QJsonObject makeBpmKeyEntry(const BpmKeyChange& change,
        const QString& relpath,
        const QString& artist,
        const QString& title,
        const QDateTime& time);

/// CP162 (IDEA-27): "Approve BPM" in the track menu = this BPM is Andy's → a HIGH
/// BPM entry (box: database + MP3, rounded there) even though the value didn't change.
QJsonObject makeApprovedBpmEntry(const QString& location,
        const QString& relpath,
        double bpm,
        const QString& artist,
        const QString& title,
        const QDateTime& time);

/// CP156 (TAG_IN_MIXXX_PLAN step 5, laptop MP3 scan): an MP3 under library_root as
/// last seen on this computer - size + mtime to spot a change, and the FILE's own
/// comment / grouping at that time (what a tagger run on the laptop is diffed against).
struct LaptopFile {
    qint64 size = -1;
    qint64 mtimeMs = 0;
    QString comment;
    QString grouping;
};
using LaptopFileMap = QHash<QString, LaptopFile>; // relpath -> state

/// <settings>/track_edits/laptop_files.json. Missing = first scan: remember only.
QString laptopFilesPath(const QString& settingsPath);
/// False if missing or unreadable (*pMap untouched then).
bool readLaptopFiles(const QString& settingsPath, LaptopFileMap* pMap);
/// Atomic (QSaveFile); false if not written.
bool writeLaptopFiles(const QString& settingsPath, const LaptopFileMap& map);

/// The outbox entry for a file whose tags changed ON THIS COMPUTER (e.g. a tagger
/// run), from ITS old tags to ITS new tags - never against the box or the Mixxx row
/// (a laptop copy is older than a box-rewritten file; diffing those would undo box
/// edits). Hand tags only (machine fields and the AndyS token are ignored): new ones
/// -> add (a dated rating LLLyymmdd -> rates), gone ones -> remove; the hand energy
/// code in GROUPING changed -> energy ("" = removed). No BPM / key (Mixxx is the BPM
/// source). source "laptop-file", base_comment / base_grouping = the old file values.
/// Empty object if nothing of that changed (e.g. only reordered, or other frames).
QJsonObject laptopFileEntry(const QString& relpath,
        const QString& location,
        const LaptopFile& before,
        const LaptopFile& now,
        const QString& artist,
        const QString& title,
        const QDateTime& time);

/// Result of one scan of library_root (runs in a worker thread: touches no Mixxx state).
struct LaptopScan {
    LaptopFileMap files;        // the new cache (all MP3s found)
    QList<QJsonObject> entries; // outbox entries for files changed on this computer
    int filesSeen = 0;
    int filesRead = 0;          // tags (re-)read: new or size/mtime moved
    int unreadable = 0;         // tags could not be read: old state kept, tried again
};
/// Walks `libraryRoot` (*.mp3, case-insensitive), stats every file and reads the tags
/// only of files that are new or whose size / mtime moved. With `remember` (first scan,
/// no cache yet) nothing is diffed. A file without a cache entry (new download, new
/// recording) is only remembered.
LaptopScan scanLaptopFiles(const QString& libraryRoot,
        const LaptopFileMap& cache,
        bool remember,
        const QDateTime& time);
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
/// Startup: tries each URL once (in order), then
///  - CP153 (TAG_IN_MIXXX_PLAN step 3) PUSHES the tag-edit outbox first (POST
///    /api/edits, per-id answers; only "confirmed" entries move to the archive, the
///    Mixxx row then takes the box's comment / grouping). A failed push stops the sync
///    before anything is pulled,
///  - pages /api/changes since the last synced revision and ASKS (CP153) whether to
///    load the tags and/or the new songs; with tags it
///  - writes comment / grouping / composer of every changed song into the
///    Mixxx library rows of its files that exist locally (box wins; an empty
///    box value clears a local one only if the box marks it as removed by Andy),
///  - after asking ("N new songs, X GB — Download / Not now"; Not now = offered
///    again next sync) downloads files that don't exist locally into library_root (never
///    overwrites: written as *.boxsync-part, renamed only if the size matches
///    and the target still doesn't exist),
///  - CP232: songs whose audio was replaced on the box: asks "Replace / Keep mine / Not
///    now" and swaps only after "Replace" (see replaced.h); "Keep mine" is remembered for
///    that version in boxsync_state.json ("declined_versions"),
///  - CP136 (B6b): scans library_root (audio files only, nothing outside it),
///    asks the box which relpaths it lacks (POST /api/missing) and, after asking
///    ("N new files on this computer, X GB — Upload / Not now"), uploads them
///    (PUT /api/upload). The box never overwrites and drops files whose audio it
///    already has elsewhere in the library.
///  - CP145 (IDEA-25): pulls the side files the box lists (GET /api/sidefiles) when
///    their sha256 differs: similarity.sqlite (next to the music, where the
///    similarity index looks) and search_tags.txt (settings dir). Verified, then
///    swapped in; a file Windows keeps locked is parked as *.boxsync-new and
///    swapped at the next start. The search box reads the tag list at the next
///    start, the others are active at once.
///  - CP145 (IDEA-23): uploads a consistent snapshot of mixxxdb.sqlite
///    (VACUUM INTO) to the box archive (PUT /api/mixxxdb; the box keeps it only
///    if it changed). Andy 2026-11-24: ONLY as part of a sync he starts himself.
///    Next to it the rating logs and the smart playlist file (PUT /api/settings).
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
    /// CP153: songs with tag edits not yet confirmed by the box (shown in the Box menu).
    int unsyncedCount() const {
        return m_unsyncedCount;
    }
    /// Safe to call repeatedly (same menu bar → no-op).
    void attachToMenuBar(QMenuBar* pMenuBar);
    /// CP184 (roadmap G4): returns the tracks loaded in decks / samplers / preview decks.
    /// start() saves the modified ones to the DB first - Mixxx only writes a loaded
    /// track's edits (BPM, key, cues) when it leaves the track cache, so without this
    /// Ctrl+B read the OLD values of every loaded track. Unset (tests) = nothing saved.
    void setLoadedTracksProvider(std::function<TrackPointerList()> provider) {
        m_loadedTracksProvider = std::move(provider);
    }
    /// CP196 (M3): reloads the controller mappings that use the given (just replaced) files.
    void setControllerReloader(std::function<void(const QStringList&)> reloader) {
        m_controllerReloader = std::move(reloader);
    }

  public slots:
    /// CP250: the songs he never wants here, to take some off the list again.
    void showIgnoredSongs();
    /// Starts a sync (or just shows the dialog if one is running).
    void start();
    /// Startup sync: the dialog only appears when something needs Andy
    /// (a question, an error, or actual changes) — a zero-change sync stays invisible.
    void startAutomatic();
    void showDialog();
    /// CP153: re-reads the outbox for the unsynced count in the Box menu title.
    void refreshUnsyncedCount();

  signals:
    /// CP153: entries left the outbox (confirmed by the box) - Unsynced view refresh.
    void outboxChanged();
    /// CP249: files on this computer have another place now, by this sync or found by it.
    void filesMovedHere();

  private:
    enum class State {
        Idle,
        Connecting,
        Pushing,            // CP153: sending the outbox (Mixxx tag edits) to the box
        AwaitingPlaceChoice, // CP240: "you moved files here, move them on the box too?"
        AwaitingPullChoice, // CP153: "load tags / new songs from the box?"
        Moving,             // CP239: files that were moved on the box
        Fetching,
        Applying,
        AwaitingConsent, // tags done, new songs found — waiting for "Download"
        Downloading,
        CheckingReplaced,      // CP232: is the file here an older version of the box's?
        AwaitingReplaceChoice, // CP232: "Replace / Keep mine / Not now"
        Replacing,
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
        QString relpath;
        QString name; // "Artist - Title"
        QString localPath;
        qint64 size;
        QJsonObject song;
        qint64 songRev;
        qint64 fileRev;
    };
    struct Upload {
        QString relpath;
        QString localPath;
        qint64 size;
    };
    struct SettingsFile {
        QString name; // relative to the settings folder, '/' separators
        QByteArray data;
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
    /// Audit 2026-12-24: true (state Failed, dialog shown) if library_root isn't there,
    /// e.g. the external drive is not plugged in. Going on would forget the laptop's MP3s.
    bool stopWithoutMusicFolder();
    void tryNextUrl();
    // CP161: only after the hello proof - the first request that carries the token.
    void requestInfo(const QString& base);
    // CP153 push-first: outbox -> box, per-id confirm, archive, Mixxx rows := box answer.
    void queueBpmKeyChanges();
    // CP162 (IDEA-27): GET /api/bpms → approve BPMs that match Andy's box BPM, then fetchChanges
    void fetchBoxBpms();
    void approveFromBox(const QHash<QString, double>& boxHighBpms);
    // CP181 AUTO MARKERS: GET /api/markers → unchecked ⏱ 🔑 Ⓒ (CP233) hotcues from pad 9 up, then fetchChanges
    void fetchBoxMarkers();
    /// Lists the songs with something new to place (m_markerSongs).
    void planAutoMarkerSongs(const QHash<QString, QJsonArray>& boxMarkers);
    /// CP233: some songs per event-loop tick (the first choruses are many songs), then fetchChanges.
    void placeMarkerBatch();
    void placeMarkersOn(TrackId trackId,
            const QList<mixxx::bargrid::AutoMarkerSuggestion>& suggestions);
    /// N3 (Andy): once, every auto marker Ctrl+B placed on pads
    /// 5–8 (checked or not) moves to the first pad 9+ free on the track AND its
    /// stem/original counterpart.
    void moveAutoMarkersToBankTwo(const QHash<int, QSet<QString>>& placedKeys);
    /// CP240 (Andy): files he moved or renamed on this computer. Before the push, so his
    /// edits, BPMs and the change list find them. Then scanLaptopFilesThenPush().
    void findMovesHere();
    void onPlacesCompared(const boxsync::PlacesAnswer& answer,
            const QList<boxsync::PlaceHere>& sameAudio);
    /// His answer, some files per request.
    void sendPlaces(const QList<boxsync::PlaceHere>& places, const QString& answer);
    void sendPlacesNext();
    /// The audio files under library_root: relpath -> size.
    QHash<QString, qint64> audioFilesHere() const;
    // CP156: laptop MP3 scan (worker thread), then queueBpmKeyChanges + push.
    void scanLaptopFilesThenPush();
    void onLaptopScanDone(const boxsync::LaptopScan& scan, bool remember);
    void pushEdits();
    void pushNextBatch();
    void finishPush(const QString& error);
    /// Songs with an edit in the outbox right now (the pull leaves them alone).
    void refreshPendingEditPaths();
    /// CP239 (Andy): files of the changed songs that are here at a place they had on the box
    /// before (m_moves), then planPull().
    void findMovedFiles();
    /// Where the file of this box path is on this computer now: a file that was moved on the
    /// box and not here yet is still at its old place. Empty = not here.
    QString placeOf(const QString& localPath) const;
    /// Some files per event-loop tick, then loadFromBox().
    void moveBatch();
    /// Not moved this time: offered again next sync.
    void leaveMoveForNextSync(const boxsync::MovedFile& file);
    /// What he ticked in the pull question, after the moves: tags, then new songs.
    void loadFromBox();
    /// After the change list arrived: counts what a pull would do, then asks.
    void planPull();
    /// Lists the box's warnings and unconfirmed edits under the summary.
    void updateSummaryDetail();
    bool metadataExportOn() const;
    void fetchChanges(qint64 since);
    void applyBatch();
    /// Returns true if the Mixxx row changed.
    bool applySongToLocalFile(const QJsonObject& song, const QString& localPath);
    /// CP169 (C2): would loading this song's box tags change any of its Mixxx rows?
    /// (same field rule as applySongToLocalFile)
    bool boxTagsWouldChangeLocal(const QJsonObject& song);
    void downloadNext();
    /// "Stop downloading": this song and the remaining ones are offered again next sync.
    void stopDownloads();
    /// A song that was offered but not loaded: re-sent (and offered) next sync.
    void leaveForNextSync(const Download& dl);
    // CP232 (Andy): songs whose audio was replaced on the box, between downloads and uploads.
    void startReplaceCheck();
    void askToReplace(const QList<boxsync::ReplacedSong>& songs);
    void keepMine(); // his no: never asked again for these versions / places
    void replaceNext();
    /// "Not now", stopped, failed, or on a deck: offered again next sync.
    void leaveReplaceForNextSync(const boxsync::ReplacedSong& song);
    bool isOnADeck(const QString& localPath) const;
    /// CP237: stems that are only on the external drive count as here, also while it
    /// is away: never downloaded again, and their tags are kept up to date.
    void refreshDriveStems();
    bool isHere(const QString& localPath) const;
    TrackPointer getOrAddTrackAt(const QString& localPath) const;
    void acceptDownloads(); // also "Upload" in AwaitingUploadConsent
    void startUploadCheck();
    void uploadNext();
    void onSecondaryButton(); // "Run in background" / "Close" / "Not now"
    void finish();
    // CP145: run once per sync between the uploads and the summary.
    void startSideFiles();
    void downloadSideFileNext();
    /// N1 (Andy): `atStart` = right after connecting, before
    /// anything from the box touches the DB (a failure stops the sync there);
    /// at the end only uploaded when the sync changed the DB since then.
    void backupDatabase(bool atStart = false);
    /// Audit 2026-12-24: rating logs (live_sessions) + smart playlist file, only what the
    /// box doesn't have yet. A problem here is reported and never stops the sync.
    void backupSettingsFiles();
    void uploadSettingsFileNext();
    void fetchControllerInfo();   // CP196: before the pull question
    void startIncoming();         // CP196: Clawy's playlist queue, then the controller
    void installControllerNext(); // CP196: download the pair, back up, install, reload
    QString sideFileLocalPath(const QString& name, const QString& target) const;
    /// Swaps in side files parked as *.boxsync-new by an earlier sync (locked then).
    void applyPendingSideFiles();
    void setState(State state, const QString& message);
    void updateUi();
    /// CP250: the count and the table of the new songs, from m_downloads.
    void updateNewSongs();
    void setSongsShown(bool show);
    /// "Never import" on the selected new songs.
    void ignoreSelectedSongs();
    bool isRunning() const;
    void fillIgnoredSongs();
    void offerSelectedAgain();
    void ensureDialog();

    TrackCollectionManager* const m_pTrackCollectionManager;
    std::function<TrackPointerList()> m_loadedTracksProvider; // CP184
    /// CP184: saves modified loaded tracks so the sync reads their current values.
    void saveLoadedTracks();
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
    int m_unsyncedCount = 0;

    // CP153 push state
    QList<QJsonObject> m_pushQueue;           // wire entries, outbox order
    QHash<QString, QJsonObject> m_outboxById; // the full outbox entries (location, artist, title)
    int m_pushIndex = 0;
    boxsync::PushOutcome m_push;
    int m_pushNoRelpath = 0;  // outside library_root: can't be sent
    int m_bpmKeyQueued = 0;   // CP154: BPM/key changes added to the outbox this sync
    int m_bpmKeyAdjusted = 0; // CP155: of those, changed by Andy (high confidence)
    bool m_bpmKeyBaselineCreated = false; // CP154: first run, snapshot only
    QString m_bpmKeyProblem;  // CP154: why BPM/key changes could not be queued
    int m_bpmApprovedOwn = 0;  // CP162: BPMs Andy changed in Mixxx → approved at this sync
    int m_bpmApprovedAuto = 0; // CP162: BPMs approved because they match the box
    QStringList m_bpmMismatches; // CP162: box has Andy's BPM, Mixxx's differs
    QString m_bpmApprovalProblem; // CP162: why the box BPMs could not be compared
    int m_autoMarkersPlaced = 0;      // CP181: unchecked change markers placed this sync
    int m_autoMarkerTracks = 0;       // CP181: on that many tracks
    int m_keyMarkersPlaced = 0;       // CP182: of m_autoMarkersPlaced, key-change (🔑) markers
    int m_chorusMarkersPlaced = 0;    // CP233: of m_autoMarkersPlaced, chorus (Ⓒ) markers
    struct MarkerSong {
        TrackId id;
        QList<mixxx::bargrid::AutoMarkerSuggestion> suggestions;
    };
    QList<MarkerSong> m_markerSongs; // CP233: still to do this sync
    int m_markerIndex = 0;
    QHash<int, QSet<QString>> m_placedMarkerKeys; // andy_auto_marker_placed, by track id
    int m_autoMarkersNoFreePad = 0;   // CP181: skipped, pads 5–16 all taken
    int m_autoMarkersFallback = 0;    // N3: placed on pads 5–8 because 9–16 were full
    int m_autoMarkersMoved = 0;       // N3 one-off: moved from pads 5–8 to 9+
    int m_autoMarkersNotMoved = 0;    // N3 one-off: no pad 9–16 free (stayed on 5–8)
    QString m_autoMarkerProblem;      // CP181: why the box suggestions were not placed
    int m_laptopQueued = 0;          // CP156: laptop file tag changes added to the outbox
    int m_laptopRemembered = -1;     // CP156: first scan: files remembered (-1 = not a first scan)
    int m_laptopUnreadable = 0;      // CP156: MP3s whose tags could not be read
    QString m_laptopProblem;         // CP156: why laptop changes could not be queued
    int m_pushArchived = 0;
    bool m_pushArchiveFailed = false;
    // CP209 (Andy): a failed push offers "Download anyway"; edited songs keep their version.
    bool m_pushFailed = false;    // the Failed state came from the push (button offered)
    bool m_pullWithoutPush = false; // Andy chose "Download anyway"
    QString m_pushError;          // the real reason, for the summary
    int m_pushUnsent = 0;         // edits that stay in the outbox
    // CP153 pull choice
    bool m_pullTags = true;
    int m_pullTagSongs = 0;   // changed songs with a local file
    // CP201 (Andy 2026-12-09): names behind the pull question's counts ("Show songs").
    QStringList m_pullTagNames;
    bool m_pullDeclined = false;

    // run state
    State m_state;
    QString m_message;
    int m_urlIndex;
    bool m_sawUnauthorized;
    // CP161: something answered at a box URL but gave no / a wrong hello proof
    bool m_sawUnproven = false;
    QByteArray m_helloNonce;
    bool m_quiet = false; // automatic sync: dialog hidden until there is something to show
    QString m_baseUrl;
    qint64 m_lastRev;
    // CP169 (C2): revs our own confirmed pushes made, kept in boxsync_state.json until
    // last_rev passes them (a declined pull must not bring them back as "box changes").
    QSet<qint64> m_ownRevs;
    QSet<qint64> m_fileChangedSongIds; // this sync's /api/changes "files"
    int m_echoSongs = 0;               // own edits coming back, not offered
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
    bool m_downloadsStopped = false;
    QSet<QString> m_notLoadedPaths; // offered by the box, not loaded this sync
    // CP232 replaced songs
    bool m_nothingFromBox = false; // "Not now" on the pull question
    boxsync::DeclinedVersions m_declinedVersions; // kept in boxsync_state.json
    boxsync::IgnoreList m_ignored;                // CP250, the same
    int m_ignoredNow = 0;                         // put on it in this sync
    QHash<QString, TrackId> m_driveStems; // CP237, see refreshDriveStems()
    QList<boxsync::MovedFile> m_moves;     // CP239
    QHash<QString, QString> m_oldPlaces;   // not moved yet: pathKey(box path) -> place here
    QStringList m_movesAtBothPlaces;       // names
    int m_moveIndex = 0;
    int m_moved = 0;
    int m_movesLater = 0;                  // all that are offered again
    int m_failedMoves = 0;                 // of those
    QStringList m_movesInUse;              // of those, names
    QList<boxsync::PlaceHere> m_placesHere; // CP240: moved here, to ask about
    QList<QPair<boxsync::PlaceHere, QString>> m_placeAnswers; // still to send: "moves" / "keep" / "later"
    QSet<QString> m_movedToBox;             // pathKeys: the box has them there now
    int m_placesKept = 0;                   // his no
    int m_placesLater = 0;                  // not now
    QStringList m_failedPlaces;             // names, with the reason
    QString m_placesProblem;
    QList<boxsync::ReplacedSong> m_replaces;
    int m_replaceIndex = 0;
    int m_replaced = 0;
    int m_replacesKept = 0;           // "Keep mine"
    int m_replacesLater = 0;          // "Not now" / stopped
    int m_failedReplaces = 0;
    QStringList m_replacesOnDeck;     // names
    QStringList m_replacesOtherRate;  // names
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
    QString m_startBackupResult; // N1: summary line for the backup at the start
    QByteArray m_startBackupSha; // N1: the DB as it was at the start (end backup only if changed)
    bool m_backupFailed = false;
    QList<SettingsFile> m_settingsFiles; // still to send
    int m_settingsFilesSent = 0;
    QString m_settingsProblem;
    // CP196 (M3) playlists from Clawy + controller pair
    boxsync::IncomingImport m_incoming;
    QString m_incomingProblem;
    std::function<void(const QStringList&)> m_controllerReloader;
    bool m_controllerOffer = false;   // the box has a newer controller version
    bool m_installController = false; // ticked + "Load"
    int m_controllerBoxVersion = -1;
    int m_controllerLocalVersion = -1;
    QList<SideFile> m_controllerFiles; // name, sha256, size (localPath unused)
    QHash<QString, QByteArray> m_controllerData;
    int m_controllerIndex = 0;
    QString m_controllerResult; // summary line

    // ui
    QPointer<QDialog> m_pDialog;
    QPointer<QLabel> m_pStatusLabel;
    QPointer<QLabel> m_pDetailLabel;
    QPointer<QProgressBar> m_pProgress;
    QPointer<QPushButton> m_pBackgroundButton;
    QPointer<QPushButton> m_pRetryButton;
    QPointer<QPushButton> m_pDownloadButton;
    QPointer<QPushButton> m_pStopButton; // while songs download
    QPointer<QPushButton> m_pKeepButton; // CP232: "Keep mine"
    QPointer<QCheckBox> m_pPullTagsCheck;
    QPointer<QCheckBox> m_pPullFilesCheck;
    QPointer<QCheckBox> m_pPullMovesCheck; // CP239: "Moved on the box"
    QPointer<QCheckBox> m_pControllerCheck; // CP196: "Install controller vNN + reload"
    QPointer<QLabel> m_pSummaryDetailLabel; // CP153: box warnings / unconfirmed edits after a sync
    QPointer<QPushButton> m_pSongsButton;   // CP201: "Show songs" on the pull question
    QPointer<QPlainTextEdit> m_pSongsList;  // CP201: which songs (hidden until clicked)
    QPointer<QWidget> m_pNewSongs;          // CP250: the new ones, with their place
    QPointer<QTreeWidget> m_pNewSongsTable;
    QPointer<QDialog> m_pIgnoredDialog;
    QPointer<QTreeWidget> m_pIgnoredTable;
    QPointer<QMenuBar> m_pMenuBar;
    QPointer<QMenu> m_pMenu;
};
