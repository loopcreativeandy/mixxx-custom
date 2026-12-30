#include "library/boxsync/boxsync.h"

#include "library/sidecar/sidecarpathmatcher.h"

#include <QAction>
#include <QCheckBox>
#include <QClipboard>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDialog>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QGuiApplication>
#include <QHash>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QKeySequence>
#include <QMenu>
#include <QMenuBar>
#include <QMessageAuthenticationCode>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSqlError>
#include <QSqlQuery>
#include <QTimer>
#include <QTreeWidget>
#include <QUrlQuery>
#include <QUuid>
#include <QVBoxLayout>
#include <QtConcurrentRun>
#include <algorithm>
#include <cmath>
#include <limits>

#include "controllers/defs_controllers.h"
#include "library/bpmapproval/bpmapproval.h"
#include "library/drivestems.h"
#include "library/stemoriginal.h"
#include "library/stempairfollower.h"
#include "library/library_prefs.h"
#include "library/queryutil.h"
#include "library/relocatedtrack.h"
#include "library/trackcollection.h"
#include "library/trackedits/tagedit.h"
#include "library/trackcollectionmanager.h"
#include "moc_boxsync.cpp"
#include "sources/metadatasourcetaglib.h"
#include "track/keyutils.h"
#include "track/bargrid.h"
#include "track/globaltrackcache.h"
#include "track/track.h"
#include "track/trackmetadata.h"
#include "track/trackref.h"
#include "util/logger.h"

namespace {

const mixxx::Logger kLogger("BoxSync");

constexpr int kConnectTimeoutMs = 3000;   // per URL, tried once at startup
constexpr int kStallTimeoutMs = 30000;    // no bytes for this long → abort
constexpr int kPageSize = 2000;
constexpr int kApplyBatch = 40;           // songs per event-loop tick (keeps the UI alive)
constexpr int kMoveBatch = 20;            // the same for files moved on the box
constexpr int kPlaceBatch = 500;          // moved files per request to the box
constexpr int kMarkerBatch = 20;          // the same for suggested markers (loads and saves each song)
constexpr int kPushBatch = 100;           // CP153: edits per POST /api/edits (box max 500)
constexpr int kPushTimeoutMs = 120000;    // CP153: the box writes + proves MP3s per edit
constexpr int kMaxListedLines = 12;       // CP153: warnings / problems listed in the dialog
constexpr int kAutoCloseMs = 4000;        // dialog closes itself when nothing needs attention
const QString kPartSuffix = QStringLiteral(".boxsync-part");
const QString kNewSuffix = QStringLiteral(".boxsync-new"); // CP145: verified, waiting for an unlock
const QString kDbSnapshotName = QStringLiteral("mixxxdb-boxsync-snapshot.sqlite");
constexpr qint64 kMaxSideFileBytes = 256LL << 20;
constexpr qint64 kMaxSettingsFileBytes = 32LL << 20; // = server.py MAX_SETTINGS
const QString kSearchTagsName = QStringLiteral("search_tags.txt");
// CP145: the only side files Mixxx accepts, whatever the box lists.
// CP148: + lyrics.sqlite (lyrics view).
const QStringList kSideFileNames = {QStringLiteral("similarity.sqlite"),
        QStringLiteral("lyrics.sqlite"),
        kSearchTagsName};
/// [group] key under which a side file's path can be configured (same keys the
/// SimilarityIndex / LyricsIndex read), for the files that live next to the music.
std::pair<QString, QString> sideFileConfigKey(const QString& name) {
    if (name == QStringLiteral("similarity.sqlite")) {
        return {QStringLiteral("[Similarity]"), QStringLiteral("index_path")};
    }
    if (name == QStringLiteral("lyrics.sqlite")) {
        return {QStringLiteral("[Lyrics]"), QStringLiteral("index_path")};
    }
    return {};
}

QByteArray sha256Hex(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return QByteArray();
    }
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!hash.addData(&file)) {
        return QByteArray();
    }
    return hash.result().toHex();
}

/// Windows can't rename over an existing file: remove, then rename. Returns
/// false (target untouched or already removed-and-restorable never happens:
/// the remove is the only step that can fail while the file is locked).
bool replaceFile(const QString& source, const QString& target) {
    if (QFile::exists(target) && !QFile::remove(target)) {
        return false; // locked (open in Mixxx / another program)
    }
    return QFile::rename(source, target);
}
// B6b: only these go up to the box (same list as tagdb.AUDIO_EXT on the box),
// and (audit F1) only these come down from it.
const QStringList kAudioExtensions = {QStringLiteral("mp3"),
        QStringLiteral("flac"),
        QStringLiteral("m4a"),
        QStringLiteral("wav"),
        QStringLiteral("ogg"),
        QStringLiteral("opus"),
        QStringLiteral("aiff"),
        QStringLiteral("aif")};

QString configPath(const UserSettingsPointer& pConfig) {
    return QDir(pConfig->getSettingsPath()).filePath(QStringLiteral("boxsync.json"));
}

// CP152: one spelling per file for the pending-edits check.
QString pendingKey(const QString& path) {
    const QString clean = QDir::cleanPath(QDir::fromNativeSeparators(path));
#ifdef Q_OS_WIN
    return clean.toLower();
#else
    return clean;
#endif
}

// CP153: Mixxx writing MP3 tags itself breaks "only the box writes MP3s".
bool metadataExportOnIn(const UserSettingsPointer& pConfig) {
    return pConfig->getValue<bool>(mixxx::library::prefs::kSyncTrackMetadataConfigKey, false);
}

QString statePath(const UserSettingsPointer& pConfig) {
    return QDir(pConfig->getSettingsPath()).filePath(QStringLiteral("boxsync_state.json"));
}

// Box → Mixxx fields (Andy 2026-11-18). BPM/key go the other way (phase 2).
struct FieldBinding {
    const char* name;
    QString (Track::*get)() const;
    void (Track::*set)(const QString&);
};
const FieldBinding kFields[] = {
        {"comment", &Track::getComment, &Track::setComment},
        {"grouping", &Track::getGrouping, &Track::setGrouping},
        {"composer", &Track::getComposer, &Track::setComposer},
};

/// CP169: the one rule "loading this box value changes the Mixxx field" - used by the
/// pull itself and by the echo check. An empty box value means "the box knows
/// nothing" and keeps what Mixxx has, unless the box marks the field as removed by
/// Andy ("cleared": "comment,grouping", audit 2026-12-24).
bool boxFieldDiffers(const QJsonObject& song, const Track& track, const FieldBinding& field) {
    const QString boxValue = song.value(QLatin1String(field.name)).toString();
    if (boxValue.isEmpty() &&
            !song.value(QStringLiteral("cleared"))
                     .toString()
                     .split(QChar(','))
                     .contains(QLatin1String(field.name))) {
        return false;
    }
    return (track.*(field.get))() != boxValue;
}

// CP250: the table of new songs and the one of ignored songs.

/// Sorts A-Z whatever the case, sizes as numbers.
class SongRow : public QTreeWidgetItem {
  public:
    using QTreeWidgetItem::QTreeWidgetItem;
    bool operator<(const QTreeWidgetItem& other) const override {
        const int column = treeWidget() ? treeWidget()->sortColumn() : 0;
        if (column == 2) {
            return data(2, Qt::UserRole).toLongLong() < other.data(2, Qt::UserRole).toLongLong();
        }
        return text(column).compare(other.text(column), Qt::CaseInsensitive) < 0;
    }
};

QTreeWidget* makeSongTable(QWidget* pParent) {
    auto* pTable = new QTreeWidget(pParent);
    pTable->setHeaderLabels({BoxSync::tr("Song"), BoxSync::tr("File in the music folder"), BoxSync::tr("MB")});
    pTable->setRootIsDecorated(false);
    pTable->setUniformRowHeights(true);
    pTable->setAlternatingRowColors(true);
    pTable->setSelectionMode(QAbstractItemView::ExtendedSelection);
    pTable->setTextElideMode(Qt::ElideMiddle);
    pTable->setMinimumSize(820, 260);
    pTable->header()->setStretchLastSection(false);
    pTable->header()->setSectionResizeMode(1, QHeaderView::Stretch);
    pTable->header()->resizeSection(0, 320);
    pTable->header()->resizeSection(2, 70);
    pTable->setSortingEnabled(true);
    pTable->sortByColumn(0, Qt::AscendingOrder);
    auto* pCopy = new QAction(BoxSync::tr("Copy"), pTable);
    pCopy->setShortcut(QKeySequence::Copy);
    pCopy->setShortcutContext(Qt::WidgetShortcut);
    pTable->addAction(pCopy);
    pTable->setContextMenuPolicy(Qt::ActionsContextMenu);
    QObject::connect(pCopy, &QAction::triggered, pTable, [pTable] {
        QStringList lines;
        const auto rows = pTable->selectedItems();
        for (const QTreeWidgetItem* pRow : rows) {
            lines << pRow->text(0) + QChar('\t') + pRow->text(1);
        }
        QGuiApplication::clipboard()->setText(lines.join(QChar('\n')));
    });
    return pTable;
}

void addSongRow(QTreeWidget* pTable, const QString& name, const QString& relpath, qint64 size) {
    auto* pRow = new SongRow(QStringList{name,
            relpath,
            QString::number(std::max<qint64>(size, 0) / 1048576.0, 'f', 1)});
    pRow->setData(2, Qt::UserRole, size);
    pRow->setTextAlignment(2, Qt::AlignRight | Qt::AlignVCenter);
    pRow->setToolTip(0, name);
    pRow->setToolTip(1, relpath);
    pTable->addTopLevelItem(pRow);
}

QStringList selectedRelpaths(const QTreeWidget* pTable) {
    QStringList relpaths;
    const auto rows = pTable->selectedItems();
    for (const QTreeWidgetItem* pRow : rows) {
        relpaths << pRow->text(1);
    }
    return relpaths;
}

} // namespace

BoxSync::BoxSync(TrackCollectionManager* pTrackCollectionManager,
        UserSettingsPointer pConfig,
        QWidget* pParentWindow)
        : QObject(pParentWindow),
          m_pTrackCollectionManager(pTrackCollectionManager),
          m_pConfig(std::move(pConfig)),
          m_pParentWindow(pParentWindow),
          m_pNetwork(new QNetworkAccessManager(this)),
          m_state(State::Idle),
          m_urlIndex(0),
          m_sawUnauthorized(false),
          m_lastRev(0),
          m_serverRev(0),
          m_minFailedRev(std::numeric_limits<qint64>::max()),
          m_applyIndex(0),
          m_downloadIndex(0),
          m_pDownloadFile(nullptr),
          m_updatedTracks(0),
          m_downloaded(0),
          m_skippedExisting(0),
          m_failedDownloads(0),
          m_declinedDownloads(0),
          m_uploadIndex(0),
          m_pUploadFile(nullptr),
          m_uploaded(0),
          m_uploadDuplicates(0),
          m_uploadExisting(0),
          m_failedUploads(0),
          m_declinedUploads(0) {
    // CP161 (pre-gig review): never follow a redirect - every request carries
    // the token, and the box itself never redirects.
    m_pNetwork->setRedirectPolicy(QNetworkRequest::ManualRedirectPolicy);
    if (isConfigured()) {
        // CP145: side files parked by the last sync (file was locked then).
        QTimer::singleShot(0, this, [this] {
            if (loadConfig()) {
                applyPendingSideFiles();
            }
        });
    }
}

BoxSync::~BoxSync() {
    if (m_pDownloadReply) {
        m_pDownloadReply->abort();
    }
    if (m_pUploadReply) {
        m_pUploadReply->abort();
    }
    delete m_pUploadFile; // closes it; the box drops a half-received upload
    m_pUploadFile = nullptr;
    if (m_pDownloadFile) {
        // unfinished download: drop the part file, the target was never touched
        m_pDownloadFile->close();
        m_pDownloadFile->remove();
        delete m_pDownloadFile;
        m_pDownloadFile = nullptr;
    }
    if (m_pDialog) {
        delete m_pDialog;
    }
}

bool BoxSync::isConfigured() const {
    return QFileInfo::exists(configPath(m_pConfig));
}

bool BoxSync::loadConfig() {
    QFile file(configPath(m_pConfig));
    if (!file.open(QIODevice::ReadOnly)) {
        return false;
    }
    QJsonParseError err;
    const QJsonObject obj = QJsonDocument::fromJson(file.readAll(), &err).object();
    if (err.error != QJsonParseError::NoError) {
        setState(State::Failed, tr("boxsync.json is not valid JSON: %1").arg(err.errorString()));
        return false;
    }
    m_urls.clear();
    const auto urls = obj.value(QStringLiteral("urls")).toArray();
    for (const auto& url : urls) {
        QString u = url.toString().trimmed();
        while (u.endsWith('/')) {
            u.chop(1);
        }
        if (!u.isEmpty()) {
            m_urls.append(u);
        }
    }
    m_token = obj.value(QStringLiteral("token")).toString().toUtf8();
    m_libraryRoot = boxsync::libraryRootOf(obj);
    if (m_urls.isEmpty() || m_token.isEmpty() || m_libraryRoot.isEmpty()) {
        setState(State::Failed, tr("boxsync.json needs \"urls\", \"token\" and \"library_root\"."));
        return false;
    }
    return true;
}

void BoxSync::loadState() {
    m_lastRev = 0;
    m_ownRevs.clear();
    m_declinedVersions.clear();
    m_ignored.read(QJsonObject());
    QFile file(statePath(m_pConfig));
    if (file.open(QIODevice::ReadOnly)) {
        const QJsonObject state = QJsonDocument::fromJson(file.readAll()).object();
        m_lastRev = state.value(QStringLiteral("last_rev")).toInteger(0);
        const auto ownRevs = state.value(QStringLiteral("own_revs")).toArray();
        for (const auto& rev : ownRevs) {
            m_ownRevs.insert(rev.toInteger());
        }
        const QJsonObject declined =
                state.value(QStringLiteral("declined_versions")).toObject();
        for (auto it = declined.constBegin(); it != declined.constEnd(); ++it) {
            m_declinedVersions.insert(it.key(), it.value().toString());
        }
        m_ignored.read(state);
    }
}

void BoxSync::saveState(qint64 lastRev) {
    QSaveFile file(statePath(m_pConfig));
    if (!file.open(QIODevice::WriteOnly)) {
        kLogger.warning() << "cannot write" << file.fileName();
        return;
    }
    QJsonObject obj;
    obj.insert(QStringLiteral("last_rev"), lastRev);
    obj.insert(QStringLiteral("box"), m_baseUrl);
    // CP169 (C2): own revs the pull hasn't passed yet (a declined pull keeps them).
    QList<qint64> own;
    for (const qint64 rev : std::as_const(m_ownRevs)) {
        if (rev > lastRev) {
            own.append(rev);
        }
    }
    std::sort(own.begin(), own.end());
    QJsonArray ownArray;
    for (const qint64 rev : std::as_const(own)) {
        ownArray.append(rev);
    }
    obj.insert(QStringLiteral("own_revs"), ownArray);
    // CP232: box versions he said no to, one per file.
    QJsonObject declined;
    for (auto it = m_declinedVersions.constBegin(); it != m_declinedVersions.constEnd(); ++it) {
        declined.insert(it.key(), it.value());
    }
    obj.insert(QStringLiteral("declined_versions"), declined);
    m_ignored.write(&obj);
    file.write(QJsonDocument(obj).toJson());
    if (!file.commit()) {
        kLogger.warning() << "cannot save" << file.fileName();
    }
}

QByteArray boxsync::helloProof(const QByteArray& token, const QByteArray& nonceHex) {
    const QByteArray message = QByteArrayLiteral("tagdb-hello:") + nonceHex;
    return QMessageAuthenticationCode::hash(message, token, QCryptographicHash::Sha256).toHex();
}

QString boxsync::libraryRootOf(const QJsonObject& config) {
    QString root = QDir::fromNativeSeparators(
            config.value(QStringLiteral("library_root")).toString().trimmed());
    while (root.endsWith('/')) {
        root.chop(1);
    }
    return root;
}

QString boxsync::configuredLibraryRoot(const QString& settingsPath) {
    QFile file(QDir(settingsPath).filePath(QStringLiteral("boxsync.json")));
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    return libraryRootOf(QJsonDocument::fromJson(file.readAll()).object());
}

QString boxsync::relpathOf(const QString& libraryRoot, const QString& location) {
    if (libraryRoot.isEmpty() || location.isEmpty()) {
        return {};
    }
    const QString root = QDir::cleanPath(QDir::fromNativeSeparators(libraryRoot)) + QChar('/');
    const QString path = QDir::cleanPath(QDir::fromNativeSeparators(location));
#ifdef Q_OS_WIN
    const Qt::CaseSensitivity cs = Qt::CaseInsensitive;
#else
    const Qt::CaseSensitivity cs = Qt::CaseSensitive;
#endif
    if (!path.startsWith(root, cs)) {
        return {};
    }
    const QString relpath = path.mid(root.size());
    // Only what the box side would accept back as a path inside library_root.
    if (localPathInside(libraryRoot, relpath).isEmpty()) {
        return {};
    }
    return relpath;
}

QString boxsync::localPathInside(const QString& libraryRoot, const QString& relpath) {
    if (libraryRoot.isEmpty() || relpath.isEmpty() || relpath.startsWith(QChar('/')) ||
            relpath.contains(QChar('\\')) || relpath.contains(QChar(':'))) {
        return {};
    }
    const QStringList segments = relpath.split(QChar('/'));
    for (const QString& segment : segments) {
        // "..", ".", "" and what Windows trims to them ("...", ".. ");
        // hidden names too, like the upload side.
        const bool onlyDotsAndSpaces = std::all_of(segment.cbegin(),
                segment.cend(),
                [](QChar ch) { return ch == QChar('.') || ch == QChar(' '); });
        if (onlyDotsAndSpaces || segment.startsWith(QChar('.'))) {
            return {};
        }
    }
    if (!kAudioExtensions.contains(QFileInfo(segments.last()).suffix().toLower())) {
        return {};
    }
    const QString root = QDir::cleanPath(libraryRoot);
    const QString prefix = root.endsWith(QChar('/')) ? root : root + QChar('/');
    const QString path = QDir::cleanPath(root + QChar('/') + relpath);
    if (!path.startsWith(prefix) || path.size() <= prefix.size()) {
        return {};
    }
    return path;
}

QJsonObject boxsync::wireEntry(const QJsonObject& outboxEntry, const QString& libraryRoot) {
    // = tagdb.EDIT_KEYS on the box (minus audio_hash / main / zd, which Mixxx doesn't send).
    static const QStringList kWireKeys = {QStringLiteral("id"),
            QStringLiteral("time"),
            QStringLiteral("add"),
            QStringLiteral("remove"),
            QStringLiteral("rates"),
            QStringLiteral("energy"),
            QStringLiteral("base_comment"),
            QStringLiteral("base_grouping"),
            QStringLiteral("bpm"),
            QStringLiteral("key"),
            QStringLiteral("bpm_conf"),
            QStringLiteral("key_conf")};
    if (outboxEntry.value(QStringLiteral("id")).toString().isEmpty()) {
        return {};
    }
    QString relpath = outboxEntry.value(QStringLiteral("relpath")).toString();
    if (relpath.isEmpty()) {
        relpath = relpathOf(libraryRoot, outboxEntry.value(QStringLiteral("location")).toString());
    }
    if (relpath.isEmpty()) {
        return {};
    }
    QJsonObject wire;
    for (const QString& key : kWireKeys) {
        const auto it = outboxEntry.constFind(key);
        if (it != outboxEntry.constEnd()) {
            wire.insert(key, it.value());
        }
    }
    wire.insert(QStringLiteral("relpath"), relpath);
    return wire;
}

void boxsync::collectPushResults(const QJsonObject& answer,
        const QStringList& sentIds,
        PushOutcome* pOutcome) {
    QHash<QString, QJsonObject> byId;
    const auto results = answer.value(QStringLiteral("results")).toArray();
    for (const auto& value : results) {
        const QJsonObject result = value.toObject();
        const QString id = result.value(QStringLiteral("id")).toString();
        if (!id.isEmpty()) {
            byId.insert(id, result);
        }
    }
    for (const QString& id : sentIds) {
        const auto it = byId.constFind(id);
        if (it == byId.constEnd()) {
            pOutcome->problems.insert(id, QObject::tr("no answer from the box"));
            continue;
        }
        const QJsonObject& result = it.value();
        QStringList warnings;
        const auto boxWarnings = result.value(QStringLiteral("warnings")).toArray();
        for (const auto& w : boxWarnings) {
            if (!w.toString().isEmpty()) {
                warnings << w.toString();
            }
        }
        if (!warnings.isEmpty()) {
            pOutcome->warnings.insert(id, warnings);
        }
        const QString status = result.value(QStringLiteral("status")).toString();
        if (status == QStringLiteral("confirmed")) {
            pOutcome->confirmed.insert(id, result);
            continue;
        }
        QString why = result.value(QStringLiteral("error")).toString();
        if (status == QStringLiteral("unknown_file")) {
            why = QObject::tr("the box doesn't know this file (yet)");
        } else if (why.isEmpty()) {
            why = status.isEmpty() ? QObject::tr("no status in the answer") : status;
        }
        pOutcome->problems.insert(id, why);
    }
}

QString boxsync::pushErrorText(int httpStatus, int networkError, const QString& errorString) {
    const auto error = static_cast<QNetworkReply::NetworkError>(networkError);
    if (httpStatus == 404) {
        return QObject::tr("the box server is too old for tag edits (no /api/edits)");
    }
    const bool stalled = error == QNetworkReply::OperationCanceledError ||
            error == QNetworkReply::TimeoutError;
    if (stalled) {
        return httpStatus == 200
                ? QObject::tr("the box took them (HTTP 200), but its answer got stuck on "
                              "the way back and nothing more arrived for %1 minutes - a "
                              "weak network?")
                          .arg(kPushTimeoutMs / 60000)
                : QObject::tr("no answer from the box for %1 minutes - a weak network?")
                          .arg(kPushTimeoutMs / 60000);
    }
    if (error != QNetworkReply::NoError) {
        return httpStatus > 0 ? QObject::tr("%1 (HTTP %2)").arg(errorString).arg(httpStatus)
                              : errorString;
    }
    return QObject::tr("HTTP %1").arg(httpStatus);
}

QSet<qint64> boxsync::ownRevsOf(const PushOutcome& outcome) {
    QSet<qint64> revs;
    for (const QJsonObject& result : outcome.confirmed) {
        const qint64 rev = result.value(QStringLiteral("rev")).toInteger(0);
        if (rev > 0) {
            revs.insert(rev);
        }
    }
    return revs;
}

QSet<qint64> boxsync::songIdsWithChangedFiles(const QJsonArray& files) {
    QSet<qint64> ids;
    for (const auto& value : files) {
        const QJsonValue songId = value.toObject().value(QStringLiteral("song_id"));
        if (!songId.isUndefined() && !songId.isNull()) {
            ids.insert(songId.toInteger());
        }
    }
    return ids;
}

bool boxsync::isOwnRevEcho(const QJsonObject& song,
        const QSet<qint64>& ownRevs,
        const QSet<qint64>& fileChangedSongIds) {
    const qint64 rev = song.value(QStringLiteral("rev")).toInteger(0);
    return rev > 0 && ownRevs.contains(rev) &&
            !fileChangedSongIds.contains(song.value(QStringLiteral("id")).toInteger(-1));
}

QList<boxsync::BpmKeyChange> boxsync::bpmKeyChanges(
        const BpmKeyMap& baseline, const BpmKeyMap& current) {
    QList<BpmKeyChange> out;
    for (auto it = current.constBegin(); it != current.constEnd(); ++it) {
        const BpmKey& now = it.value();
        const auto base = baseline.constFind(it.key());
        const bool known = base != baseline.constEnd();
        BpmKeyChange change;
        change.location = it.key();
        change.value = now;
        change.hasBpm = now.bpm > 0 && (!known || std::abs(base.value().bpm - now.bpm) > 0.001);
        change.hasKey = !now.key.isEmpty() && (!known || base.value().key != now.key);
        change.bpmHigh = change.hasBpm && known && base.value().bpm > 0;
        change.keyHigh = change.hasKey && known && !base.value().key.isEmpty();
        if (change.hasBpm || change.hasKey) {
            out.append(change);
        }
    }
    std::sort(out.begin(), out.end(), [](const BpmKeyChange& a, const BpmKeyChange& b) {
        return a.location < b.location;
    });
    return out;
}

QString boxsync::bpmKeyBaselinePath(const QString& settingsPath) {
    return QDir(settingsPath).filePath(QStringLiteral("track_edits/bpmkey_baseline.json"));
}

bool boxsync::readBpmKeyBaseline(const QString& settingsPath, BpmKeyMap* pMap) {
    QFile file(bpmKeyBaselinePath(settingsPath));
    if (!file.open(QIODevice::ReadOnly)) {
        return false;
    }
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return false;
    }
    const QJsonObject songs = doc.object().value(QStringLiteral("songs")).toObject();
    BpmKeyMap map;
    for (auto it = songs.constBegin(); it != songs.constEnd(); ++it) {
        const QJsonArray pair = it.value().toArray();
        map.insert(it.key(), BpmKey{pair.at(0).toDouble(), pair.at(1).toString()});
    }
    *pMap = map;
    return true;
}

bool boxsync::writeBpmKeyBaseline(const QString& settingsPath, const BpmKeyMap& map) {
    const QString path = bpmKeyBaselinePath(settingsPath);
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
        return false;
    }
    QJsonObject songs;
    for (auto it = map.constBegin(); it != map.constEnd(); ++it) {
        songs.insert(it.key(), QJsonArray{it.value().bpm, it.value().key});
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        return false;
    }
    file.write(QJsonDocument(QJsonObject{{QStringLiteral("songs"), songs}})
                    .toJson(QJsonDocument::Compact));
    return file.commit();
}

QJsonObject boxsync::makeBpmKeyEntry(const BpmKeyChange& change,
        const QString& relpath,
        const QString& artist,
        const QString& title,
        const QDateTime& time) {
    // Same shape as a tag edit, without add / remove / base_*: the box only sets the
    // fields that are there (Mixxx wins for BPM / key, Andy 2026-12-03).
    QJsonObject entry;
    entry[QStringLiteral("id")] = QUuid::createUuid().toString(QUuid::WithoutBraces);
    entry[QStringLiteral("relpath")] = relpath;
    entry[QStringLiteral("location")] = change.location;
    entry[QStringLiteral("artist")] = artist;
    entry[QStringLiteral("title")] = title;
    entry[QStringLiteral("time")] = time.toString(QStringLiteral("yyyy-MM-ddTHH:mm:ss"));
    entry[QStringLiteral("source")] = QStringLiteral("mixxx");
    if (change.hasBpm) {
        entry[QStringLiteral("bpm")] = change.value.bpm;
        entry[QStringLiteral("bpm_conf")] =
                change.bpmHigh ? QStringLiteral("high") : QStringLiteral("low");
    }
    if (change.hasKey) {
        entry[QStringLiteral("key")] = change.value.key;
        entry[QStringLiteral("key_conf")] =
                change.keyHigh ? QStringLiteral("high") : QStringLiteral("low");
    }
    return entry;
}

QJsonObject boxsync::makeApprovedBpmEntry(const QString& location,
        const QString& relpath,
        double bpm,
        const QString& artist,
        const QString& title,
        const QDateTime& time) {
    BpmKeyChange change;
    change.location = location;
    change.value.bpm = bpm;
    change.hasBpm = true;
    change.bpmHigh = true;
    return makeBpmKeyEntry(change, relpath, artist, title, time);
}

// ---------- CP156 laptop MP3 scan (TAG_IN_MIXXX_PLAN step 5) ----------

QString boxsync::laptopFilesPath(const QString& settingsPath) {
    return QDir(settingsPath).filePath(QStringLiteral("track_edits/laptop_files.json"));
}

bool boxsync::readLaptopFiles(const QString& settingsPath, LaptopFileMap* pMap) {
    QFile file(laptopFilesPath(settingsPath));
    if (!file.open(QIODevice::ReadOnly)) {
        return false;
    }
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return false;
    }
    const QJsonObject files = doc.object().value(QStringLiteral("files")).toObject();
    LaptopFileMap map;
    for (auto it = files.constBegin(); it != files.constEnd(); ++it) {
        const QJsonArray row = it.value().toArray();
        LaptopFile state;
        state.size = row.at(0).toInteger(-1);
        state.mtimeMs = row.at(1).toInteger(0);
        state.comment = row.at(2).toString();
        state.grouping = row.at(3).toString();
        map.insert(it.key(), state);
    }
    *pMap = map;
    return true;
}

bool boxsync::writeLaptopFiles(const QString& settingsPath, const LaptopFileMap& map) {
    const QString path = laptopFilesPath(settingsPath);
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
        return false;
    }
    QJsonObject files;
    for (auto it = map.constBegin(); it != map.constEnd(); ++it) {
        files.insert(it.key(),
                QJsonArray{it.value().size,
                        it.value().mtimeMs,
                        it.value().comment,
                        it.value().grouping});
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        return false;
    }
    file.write(QJsonDocument(QJsonObject{{QStringLiteral("files"), files}})
                    .toJson(QJsonDocument::Compact));
    return file.commit();
}

QJsonObject boxsync::laptopFileEntry(const QString& relpath,
        const QString& location,
        const LaptopFile& before,
        const LaptopFile& now,
        const QString& artist,
        const QString& title,
        const QDateTime& time) {
    // tag_normalize.DATED_TIER_RE: a dated rating goes in "rates" (one per day on the box)
    static const QRegularExpression kDatedTier(QStringLiteral("^([SABCD])\\1{2}(\\d{6})$"));
    const QStringList oldTags = mixxx::trackedits::handTags(before.comment);
    const QStringList newTags = mixxx::trackedits::handTags(now.comment);
    QStringList add;
    QJsonObject rates;
    for (const QString& tag : newTags) {
        if (oldTags.contains(tag)) {
            continue;
        }
        const QRegularExpressionMatch dated = kDatedTier.match(tag);
        if (dated.hasMatch()) {
            rates.insert(dated.captured(2), dated.captured(1));
        } else {
            add << tag;
        }
    }
    QStringList remove;
    for (const QString& tag : oldTags) {
        if (!newTags.contains(tag)) {
            remove << tag;
        }
    }
    const QString oldEnergy = mixxx::trackedits::handEnergy(before.grouping);
    const QString newEnergy = mixxx::trackedits::handEnergy(now.grouping);
    const bool energyChanged = oldEnergy != newEnergy;
    if (add.isEmpty() && remove.isEmpty() && rates.isEmpty() && !energyChanged) {
        return {};
    }
    QJsonObject entry;
    entry[QStringLiteral("id")] = QUuid::createUuid().toString(QUuid::WithoutBraces);
    entry[QStringLiteral("relpath")] = relpath;
    entry[QStringLiteral("location")] = location;
    entry[QStringLiteral("artist")] = artist;
    entry[QStringLiteral("title")] = title;
    entry[QStringLiteral("time")] = time.toString(QStringLiteral("yyyy-MM-ddTHH:mm:ss"));
    entry[QStringLiteral("source")] = QStringLiteral("laptop-file");
    entry[QStringLiteral("add")] = QJsonArray::fromStringList(add);
    entry[QStringLiteral("remove")] = QJsonArray::fromStringList(remove);
    if (!rates.isEmpty()) {
        entry[QStringLiteral("rates")] = rates;
    }
    if (energyChanged) {
        entry[QStringLiteral("energy")] = newEnergy; // "" = his energy code was removed
    }
    entry[QStringLiteral("base_comment")] = before.comment;
    entry[QStringLiteral("base_grouping")] = before.grouping;
    return entry;
}

boxsync::LaptopScan boxsync::scanLaptopFiles(const QString& libraryRoot,
        const LaptopFileMap& cache,
        bool remember,
        const QDateTime& time) {
    LaptopScan scan;
    const QString root = QDir::cleanPath(libraryRoot);
    if (root.isEmpty() || !QDir(root).exists()) {
        return scan;
    }
    QDirIterator it(root, QDir::Files | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        if (!path.endsWith(QStringLiteral(".mp3"), Qt::CaseInsensitive)) {
            continue;
        }
        const QString relpath = relpathOf(root, path);
        if (relpath.isEmpty()) {
            continue; // the box couldn't take it anyway
        }
        ++scan.filesSeen;
        const QFileInfo info(path);
        const qint64 size = info.size();
        const qint64 mtimeMs = info.lastModified().toMSecsSinceEpoch();
        const auto cached = cache.constFind(relpath);
        const bool known = cached != cache.constEnd();
        if (known && cached.value().size == size && cached.value().mtimeMs == mtimeMs) {
            scan.files.insert(relpath, cached.value());
            continue;
        }
        mixxx::TrackMetadata metadata;
        const auto imported =
                mixxx::MetadataSourceTagLib(path, QStringLiteral("mp3"))
                        .importTrackMetadataAndCoverImage(&metadata, nullptr, false);
        if (imported.first != mixxx::MetadataSource::ImportResult::Succeeded) {
            ++scan.unreadable;
            if (known) {
                scan.files.insert(relpath, cached.value()); // try again next scan
            }
            continue;
        }
        ++scan.filesRead;
        LaptopFile now;
        now.size = size;
        now.mtimeMs = mtimeMs;
        now.comment = metadata.getTrackInfo().getComment();
        now.grouping = metadata.getTrackInfo().getGrouping();
        if (known && !remember) {
            const QJsonObject entry = laptopFileEntry(relpath,
                    path,
                    cached.value(),
                    now,
                    metadata.getTrackInfo().getArtist(),
                    metadata.getTrackInfo().getTitle(),
                    time);
            if (!entry.isEmpty()) {
                scan.entries.append(entry);
            }
        }
        scan.files.insert(relpath, now);
    }
    return scan;
}

void BoxSync::saveLoadedTracks() {
    if (!m_loadedTracksProvider || !m_pTrackCollectionManager) {
        return;
    }
    int saved = 0;
    const TrackPointerList tracks = m_loadedTracksProvider();
    for (const TrackPointer& pTrack : tracks) {
        if (!pTrack || !pTrack->isDirty()) {
            continue;
        }
        if (m_pTrackCollectionManager->saveTrack(pTrack) ==
                TrackCollectionManager::SaveTrackResult::Saved) {
            ++saved;
        }
    }
    if (saved > 0) {
        kLogger.info() << "saved" << saved << "loaded track(s) before the sync";
    }
}

void BoxSync::startAutomatic() {
    if (m_state == State::Idle || m_state == State::Done || m_state == State::Unreachable ||
            m_state == State::Failed) {
        m_quiet = true;
    }
    start();
}

void BoxSync::start() {
    // A manual "Sync with box now" (or retry) always shows the dialog.
    const bool quiet = m_quiet;
    m_quiet = false;
    if (m_state == State::Connecting || m_state == State::Pushing ||
            m_state == State::AwaitingPlaceChoice || m_state == State::Moving ||
            m_state == State::AwaitingPullChoice || m_state == State::Fetching ||
            m_state == State::Applying || m_state == State::Downloading ||
            m_state == State::CheckingReplaced || m_state == State::AwaitingReplaceChoice ||
            m_state == State::Replacing || m_state == State::AwaitingConsent || m_state == State::CheckingUploads ||
            m_state == State::AwaitingUploadConsent || m_state == State::Uploading ||
            m_state == State::SideFiles || m_state == State::BackingUp) {
        showDialog();
        return;
    }
    if (!loadConfig()) {
        showDialog();
        return;
    }
    loadState();
    saveLoadedTracks();
    refreshPendingEditPaths();
    m_songs.clear();
    m_downloads.clear();
    m_applyIndex = 0;
    m_downloadIndex = 0;
    m_updatedTracks = 0;
    m_downloaded = 0;
    m_skippedExisting = 0;
    m_failedDownloads = 0;
    m_declinedDownloads = 0;
    m_downloadsStopped = false;
    m_ignoredNow = 0;
    m_notLoadedPaths.clear();
    m_nothingFromBox = false;
    m_moves.clear();
    m_oldPlaces.clear();
    m_movesAtBothPlaces.clear();
    m_moveIndex = 0;
    m_moved = 0;
    m_movesLater = 0;
    m_failedMoves = 0;
    m_movesInUse.clear();
    m_placesHere.clear();
    m_placeAnswers.clear();
    m_movedToBox.clear();
    m_placesKept = 0;
    m_placesLater = 0;
    m_failedPlaces.clear();
    m_placesProblem.clear();
    m_replaces.clear();
    m_replaceIndex = 0;
    m_replaced = 0;
    m_replacesKept = 0;
    m_replacesLater = 0;
    m_failedReplaces = 0;
    m_replacesOnDeck.clear();
    m_replacesOtherRate.clear();
    m_uploads.clear();
    m_uploadIndex = 0;
    m_uploaded = 0;
    m_uploadDuplicates = 0;
    m_uploadExisting = 0;
    m_failedUploads = 0;
    m_declinedUploads = 0;
    m_extrasDone = false;
    m_sideFiles.clear();
    m_sideFileIndex = 0;
    m_sideFilesUpdated.clear();
    m_sideFilesParked.clear();
    m_failedSideFiles = 0;
    m_backupResult.clear();
    m_startBackupResult.clear();
    m_startBackupSha.clear();
    m_backupFailed = false;
    m_settingsFiles.clear();
    m_settingsFilesSent = 0;
    m_settingsProblem.clear();
    m_incoming = boxsync::IncomingImport{};
    m_incomingProblem.clear();
    m_controllerOffer = false;
    m_installController = false;
    m_controllerBoxVersion = -1;
    m_controllerLocalVersion = -1;
    m_controllerFiles.clear();
    m_controllerData.clear();
    m_controllerIndex = 0;
    m_controllerResult.clear();
    m_pushQueue.clear();
    m_outboxById.clear();
    m_pushIndex = 0;
    m_push = boxsync::PushOutcome{};
    m_pushNoRelpath = 0;
    m_pushFailed = false;
    m_pullWithoutPush = false;
    m_pushError.clear();
    m_pushUnsent = 0;
    m_bpmKeyQueued = 0;
    m_bpmKeyAdjusted = 0;
    m_bpmKeyBaselineCreated = false;
    m_bpmKeyProblem.clear();
    m_bpmApprovedOwn = 0;
    m_bpmApprovedAuto = 0;
    m_bpmMismatches.clear();
    m_bpmApprovalProblem.clear();
    m_autoMarkersPlaced = 0;
    m_autoMarkerTracks = 0;
    m_keyMarkersPlaced = 0;
    m_chorusMarkersPlaced = 0;
    m_markerSongs.clear();
    m_markerIndex = 0;
    m_placedMarkerKeys.clear();
    m_autoMarkersNoFreePad = 0;
    m_autoMarkersFallback = 0;
    m_autoMarkersMoved = 0;
    m_autoMarkersNotMoved = 0;
    m_autoMarkerProblem.clear();
    m_laptopQueued = 0;
    m_laptopRemembered = -1;
    m_laptopUnreadable = 0;
    m_laptopProblem.clear();
    m_pushArchived = 0;
    m_pushArchiveFailed = false;
    m_pullTags = true;
    m_pullTagSongs = 0;
    m_pullDeclined = false;
    m_fileChangedSongIds.clear();
    m_echoSongs = 0;
    if (m_pSummaryDetailLabel) {
        m_pSummaryDetailLabel->clear();
    }
    m_minFailedRev = std::numeric_limits<qint64>::max();
    m_urlIndex = 0;
    m_sawUnauthorized = false;
    m_sawUnproven = false;
    m_baseUrl.clear();
    if (stopWithoutMusicFolder()) {
        return;
    }
    m_quiet = quiet;
    if (!m_quiet) {
        showDialog();
    }
    tryNextUrl();
}

bool BoxSync::stopWithoutMusicFolder() {
    if (QDir(m_libraryRoot).exists()) {
        return false;
    }
    kLogger.warning() << "library_root not found, sync stopped:" << m_libraryRoot;
    setState(State::Failed,
            tr("The music folder %1 is not there (external drive not plugged in?). The sync "
               "stopped, nothing is lost: Ctrl+B again when the folder is back.")
                    .arg(QDir::toNativeSeparators(m_libraryRoot)));
    showDialog();
    return true;
}

void BoxSync::tryNextUrl() {
    if (m_urlIndex >= m_urls.size()) {
        if (m_sawUnauthorized) {
            setState(State::Failed, tr("The box rejected the token in boxsync.json."));
            return;
        }
        if (m_sawUnproven) {
            setState(State::Failed,
                    tr("A server answered at a box address but could not prove it "
                       "is your box, so nothing was sent. Either the token in "
                       "boxsync.json is wrong, the box server is too old (no "
                       "/api/hello), or it is another device on this network."));
            return;
        }
        // Andy: try once, then wait for the "Sync with box now" button.
        setState(State::Unreachable, tr("Box not reachable."));
        if (m_quiet) {
            showDialog(); // unchanged behaviour: shown, closes itself after a few seconds
        }
        QTimer::singleShot(kAutoCloseMs, this, [this] {
            if (m_state == State::Unreachable && m_pDialog) {
                m_pDialog->hide();
            }
        });
        return;
    }
    const QString base = m_urls.at(m_urlIndex);
    setState(State::Connecting, tr("Connecting to the box (%1 of %2)…").arg(m_urlIndex + 1).arg(m_urls.size()));
    // CP161: the server proves first
    // that it knows the token (HMAC of a fresh random nonce, no token sent);
    // only then does the token go out. A device answering at the box's LAN
    // address or name on a venue network gets nothing - no token, no edits,
    // no DB backup - and can't feed tags or side files into the library.
    quint32 random[8];
    QRandomGenerator::system()->fillRange(random);
    m_helloNonce = QByteArray(reinterpret_cast<const char*>(random), sizeof(random)).toHex();
    QUrl helloUrl(base + QStringLiteral("/api/hello"));
    helloUrl.setQuery(QStringLiteral("n=") + QString::fromLatin1(m_helloNonce));
    QNetworkRequest request(helloUrl);
    request.setTransferTimeout(kConnectTimeoutMs);
    QNetworkReply* pReply = m_pNetwork->get(request);
    connect(pReply, &QNetworkReply::downloadProgress, pReply, [pReply](qint64 received, qint64) {
        if (received > 4096) {
            pReply->abort(); // a proof is ~80 bytes - don't buffer junk
        }
    });
    connect(pReply, &QNetworkReply::finished, this, [this, pReply, base] {
        pReply->deleteLater();
        const int status = pReply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        QByteArray proof;
        if (pReply->error() == QNetworkReply::NoError && status == 200) {
            proof = QJsonDocument::fromJson(pReply->readAll())
                            .object()
                            .value(QStringLiteral("proof"))
                            .toString()
                            .toLatin1();
        }
        if (!proof.isEmpty() && proof == boxsync::helloProof(m_token, m_helloNonce)) {
            requestInfo(base);
            return;
        }
        if (status > 0) {
            // an HTTP server answered there without the proof: other token,
            // an old box server, or not the box at all
            m_sawUnproven = true;
        }
        kLogger.info() << "url #" << m_urlIndex + 1
                       << "gave no box proof:" << status << pReply->errorString();
        ++m_urlIndex;
        tryNextUrl();
    });
}

void BoxSync::requestInfo(const QString& base) {
    QNetworkRequest request(QUrl(base + QStringLiteral("/api/info")));
    request.setRawHeader("Authorization", "Bearer " + m_token);
    request.setTransferTimeout(kConnectTimeoutMs);
    QNetworkReply* pReply = m_pNetwork->get(request);
    connect(pReply, &QNetworkReply::finished, this, [this, pReply, base] {
        pReply->deleteLater();
        const int status = pReply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (pReply->error() == QNetworkReply::NoError && status == 200) {
            m_baseUrl = base;
            kLogger.info() << "box reachable at url #" << m_urlIndex + 1;
            // N1: back up the DB first; then CP156 scan, CP153 edits up, pull question.
            backupDatabase(true);
            return;
        }
        if (status == 401) {
            // could be some other service on that address — keep trying the rest
            m_sawUnauthorized = true;
        }
        kLogger.info() << "url #" << m_urlIndex + 1 << "not reachable:" << pReply->errorString();
        ++m_urlIndex;
        tryNextUrl();
    });
}

// ---------- CP240 files that were moved on this computer ----------

QHash<QString, qint64> BoxSync::audioFilesHere() const {
    // B6b (Andy 2026-11-18): only files inside library_root.
    QHash<QString, qint64> sizes;
    const QString rootPrefix = m_libraryRoot + QChar('/');
    QDirIterator it(m_libraryRoot, QDir::Files | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        const QFileInfo info = it.fileInfo();
        if (info.isSymLink() || !kAudioExtensions.contains(info.suffix().toLower())) {
            continue;
        }
        const QString path = QDir::fromNativeSeparators(info.absoluteFilePath());
        if (!path.startsWith(rootPrefix, Qt::CaseInsensitive)) {
            continue;
        }
        const QString relpath = path.mid(rootPrefix.size());
        if (relpath.startsWith('.') || relpath.contains(QStringLiteral("/."))) {
            continue; // hidden files/folders: the box refuses them anyway
        }
        sizes.insert(relpath, info.size());
    }
    return sizes;
}

void BoxSync::findMovesHere() {
    if (m_libraryRoot.isEmpty()) {
        scanLaptopFilesThenPush();
        return;
    }
    setState(State::Pushing, tr("Looking for files that were moved on this computer…"));
    const QHash<QString, qint64> sizes = audioFilesHere();
    QJsonArray files;
    for (auto it = sizes.constBegin(); it != sizes.constEnd(); ++it) {
        files.append(QJsonObject{{QStringLiteral("relpath"), it.key()},
                {QStringLiteral("size"), it.value()}});
    }
    const QJsonObject body{{QStringLiteral("rev"), m_lastRev}, {QStringLiteral("files"), files}};
    QNetworkRequest request(QUrl(m_baseUrl + QStringLiteral("/api/places")));
    request.setRawHeader("Authorization", "Bearer " + m_token);
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    request.setTransferTimeout(kStallTimeoutMs);
    QNetworkReply* pReply =
            m_pNetwork->post(request, QJsonDocument(body).toJson(QJsonDocument::Compact));
    connect(pReply, &QNetworkReply::finished, this, [this, pReply, sizes] {
        pReply->deleteLater();
        const int status = pReply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (pReply->error() != QNetworkReply::NoError || status != 200) {
            // an older box server (404) or a hiccup: asked next time
            kLogger.info() << "moved files not compared:" << status << pReply->errorString();
            if (status != 404) {
                m_placesProblem = pReply->errorString();
            }
            scanLaptopFilesThenPush();
            return;
        }
        const boxsync::PlacesAnswer answer = boxsync::readPlacesAnswer(
                QJsonDocument::fromJson(pReply->readAll()).object(), sizes);
        if (answer.unknown.isEmpty() || answer.absent.isEmpty()) {
            onPlacesCompared(answer, {});
            return;
        }
        auto* pWatcher = new QFutureWatcher<QList<boxsync::PlaceHere>>(this);
        connect(pWatcher,
                &QFutureWatcher<QList<boxsync::PlaceHere>>::finished,
                this,
                [this, pWatcher, answer] {
                    pWatcher->deleteLater();
                    onPlacesCompared(answer, pWatcher->result());
                });
        const QString root = m_libraryRoot;
        pWatcher->setFuture(QtConcurrent::run([answer, root] {
            return boxsync::sameAudioHere(answer, root);
        }));
    });
}

void BoxSync::onPlacesCompared(const boxsync::PlacesAnswer& answer,
        const QList<boxsync::PlaceHere>& sameAudio) {
    refreshDriveStems();
    QList<boxsync::PlaceHere> places;
    QList<boxsync::PlaceHere> stillKept;
    const QList<boxsync::PlaceHere> all = answer.kept + answer.moved + sameAudio;
    for (const boxsync::PlaceHere& place : all) {
        const QString boxPath = boxsync::localPathInside(m_libraryRoot, place.boxRelpath);
        const QString path = boxsync::localPathInside(m_libraryRoot, place.relpath);
        const bool isRename = mixxx::drivestems::pathKey(boxPath) ==
                mixxx::drivestems::pathKey(path); // upper / lower case only
        if (boxPath.isEmpty() || path.isEmpty() || (!isRename && isHere(boxPath))) {
            continue; // a second copy (or the first one is on the external drive)
        }
        // Until the box has moved it this is where the box's file is here: not loaded
        // again, not offered as an upload, its tags arrive.
        if (boxPath != path) { // (the same: he has put it back)
            m_oldPlaces.insert(mixxx::drivestems::pathKey(boxPath), path);
        }
        places.append(place);
    }
    auto* pCollection = m_pTrackCollectionManager->internalCollection();
    for (const boxsync::PlaceHere& place : std::as_const(places)) {
        // What he did on the track at the new place counts, saved or not.
        const TrackId id = boxsync::trackAt(pCollection->database(),
                boxsync::localPathInside(m_libraryRoot, place.relpath));
        const TrackPointer pTrack =
                id.isValid() ? GlobalTrackCacheLocker().lookupTrackById(id) : TrackPointer();
        if (pTrack && pTrack->isDirty()) {
            m_pTrackCollectionManager->saveTrack(pTrack);
        }
    }
    const QList<RelocatedTrack> relocated = boxsync::followMovesHere(pCollection->database(),
            m_pConfig->getSettingsPath(),
            m_libraryRoot,
            places);
    boxsync::tracksMoved(&pCollection->getTrackDAO(), relocated);
    if (!relocated.isEmpty()) {
        emit filesMovedHere();
    }
    if (!places.isEmpty()) {
        refreshPendingEditPaths();
        emit outboxChanged(); // the Unsynced list goes by path
    }
    const qsizetype known = answer.kept.size();
    for (const boxsync::PlaceHere& place : std::as_const(places)) {
        const bool isKnown = std::any_of(answer.kept.cbegin(),
                answer.kept.cend(),
                [&place](const boxsync::PlaceHere& kept) { return kept.boxId == place.boxId; });
        if (isKnown) {
            continue;
        }
        // The file changed since his no, but it didn't move.
        (place.isKept && place.relpath == place.wasRelpath ? stillKept : m_placesHere)
                .append(place);
    }
    kLogger.info() << "at another place than on the box:" << m_placesHere.size() << "to ask about,"
                   << known << "known";
    if (m_placesHere.isEmpty()) {
        sendPlaces(stillKept, QStringLiteral("keep"));
        return;
    }
    for (const auto& place : std::as_const(stillKept)) {
        m_placeAnswers.append({place, QStringLiteral("keep")});
    }
    QStringList lines;
    for (const auto& place : std::as_const(m_placesHere)) {
        lines << QStringLiteral("%1   (%2 → %3)")
                         .arg(place.name, place.boxRelpath, place.relpath);
    }
    lines.sort(Qt::CaseInsensitive);
    ensureDialog();
    m_pSongsList->setPlainText(lines.join(QChar('\n')));
    m_pSongsList->setVisible(true);
    m_pSongsButton->setText(tr("Hide songs"));
    m_pKeepButton->setText(tr("No, leave the box as it is"));
    m_pKeepButton->setToolTip(tr("Not asked again, unless you move these files once more"));
    setState(State::AwaitingPlaceChoice,
            tr("You moved or renamed %n file(s) on this computer, the box still has them at the "
               "old place. Move them on the box too?",
                    "",
                    static_cast<int>(m_placesHere.size())));
    showDialog();
}

void BoxSync::sendPlaces(const QList<boxsync::PlaceHere>& places, const QString& answer) {
    for (const auto& place : places) {
        m_placeAnswers.append({place, answer});
    }
    m_placesHere.clear();
    if (!m_placeAnswers.isEmpty()) {
        setState(State::Pushing, tr("Telling the box where the files are…"));
    }
    sendPlacesNext();
}

void BoxSync::sendPlacesNext() {
    if (m_placeAnswers.isEmpty()) {
        scanLaptopFilesThenPush();
        return;
    }
    const auto batch = m_placeAnswers.mid(0, kPlaceBatch);
    m_placeAnswers.remove(0, batch.size());
    QJsonArray moves;
    QJsonArray keep;
    for (const auto& [place, answer] : batch) {
        if (answer == QStringLiteral("moves")) {
            moves.append(boxsync::placeEntry(place, false));
        } else {
            keep.append(boxsync::placeEntry(place, answer == QStringLiteral("later")));
        }
    }
    QNetworkRequest request(QUrl(m_baseUrl + QStringLiteral("/api/moves")));
    request.setRawHeader("Authorization", "Bearer " + m_token);
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    request.setTransferTimeout(kStallTimeoutMs);
    QNetworkReply* pReply = m_pNetwork->post(request,
            QJsonDocument(QJsonObject{{QStringLiteral("moves"), moves},
                                  {QStringLiteral("keep"), keep}})
                    .toJson(QJsonDocument::Compact));
    connect(pReply, &QNetworkReply::finished, this, [this, pReply, batch] {
        pReply->deleteLater();
        const int status = pReply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (pReply->error() != QNetworkReply::NoError || status != 200) {
            // Whatever the box did: next sync the lists are compared again.
            kLogger.warning() << "moved files not sent:" << status << pReply->errorString();
            m_placesProblem = pReply->errorString();
            m_placeAnswers.clear();
            scanLaptopFilesThenPush();
            return;
        }
        const QJsonObject obj = QJsonDocument::fromJson(pReply->readAll()).object();
        const auto moved = obj.value(QStringLiteral("moved")).toArray();
        const auto failed = obj.value(QStringLiteral("failed")).toArray();
        for (const auto& [place, answer] : batch) {
            if (answer != QStringLiteral("moves")) {
                continue;
            }
            if (moved.contains(QJsonValue(place.boxId))) {
                m_oldPlaces.remove(mixxx::drivestems::pathKey(
                        boxsync::localPathInside(m_libraryRoot, place.boxRelpath)));
                m_movedToBox.insert(mixxx::drivestems::pathKey(
                        boxsync::localPathInside(m_libraryRoot, place.relpath)));
                if (const auto it = m_declinedVersions.constFind(place.boxRelpath);
                        it != m_declinedVersions.constEnd()) {
                    const QString version = it.value();
                    m_declinedVersions.erase(it);
                    m_declinedVersions.insert(place.relpath, version);
                }
                continue;
            }
            QString why;
            for (const auto& value : failed) {
                if (value.toObject().value(QStringLiteral("id")).toInt() == place.boxId) {
                    why = value.toObject().value(QStringLiteral("why")).toString();
                }
            }
            kLogger.warning() << "not moved on the box:" << place.boxRelpath << why;
            m_failedPlaces << QStringLiteral("%1 (%2)").arg(place.name, why);
        }
        sendPlacesNext();
    });
}

// ---------- CP156 laptop MP3 scan (TAG_IN_MIXXX_PLAN step 5) ----------

void BoxSync::scanLaptopFilesThenPush() {
    const QString settingsPath = m_pConfig->getSettingsPath();
    if (m_libraryRoot.isEmpty()) {
        pushEdits();
        return;
    }
    boxsync::LaptopFileMap cache;
    bool remember = false;
    if (!boxsync::readLaptopFiles(settingsPath, &cache)) {
        if (QFileInfo::exists(boxsync::laptopFilesPath(settingsPath))) {
            // unreadable: don't guess, don't overwrite (Andy can look at it)
            m_laptopProblem = tr("the laptop file list (laptop_files.json) is unreadable");
            pushEdits();
            return;
        }
        remember = true; // first scan: only remember what the files hold now
    }
    setState(State::Pushing,
            remember ? tr("First look at the MP3s on this computer (reads every file once)…")
                     : tr("Checking the MP3s on this computer for tag changes…"));
    auto* pWatcher = new QFutureWatcher<boxsync::LaptopScan>(this);
    connect(pWatcher,
            &QFutureWatcher<boxsync::LaptopScan>::finished,
            this,
            [this, pWatcher, remember] {
                pWatcher->deleteLater();
                onLaptopScanDone(pWatcher->result(), remember);
            });
    const QString root = m_libraryRoot;
    const QDateTime now = QDateTime::currentDateTime();
    // Copies only: the worker never touches BoxSync or the Mixxx library.
    pWatcher->setFuture(QtConcurrent::run([root, cache, remember, now] {
        return boxsync::scanLaptopFiles(root, cache, remember, now);
    }));
}

void BoxSync::onLaptopScanDone(const boxsync::LaptopScan& scan, bool remember) {
    if (stopWithoutMusicFolder()) { // drive unplugged during the scan: keep the old list
        return;
    }
    const QString settingsPath = m_pConfig->getSettingsPath();
    m_laptopUnreadable = scan.unreadable;
    kLogger.info() << "laptop scan:" << scan.filesSeen << "MP3s," << scan.filesRead << "read,"
                   << scan.entries.size() << "changed," << scan.unreadable << "unreadable"
                   << (remember ? "(first scan)" : "");
    if (!scan.entries.isEmpty() &&
            !mixxx::trackedits::appendToOutbox(settingsPath, scan.entries)) {
        // the list stays as it was: the same changes are found again next sync
        m_laptopProblem = tr("could not write laptop file changes to the outbox");
        pushEdits();
        return;
    }
    // The outbox owns the changes now. A failed list write only means they are
    // queued again next time (the box takes the same add/remove twice: a no-op).
    if (!boxsync::writeLaptopFiles(settingsPath, scan.files)) {
        kLogger.warning() << "could not save the laptop file list";
        if (remember) {
            m_laptopProblem = tr("could not save the laptop file list");
        }
    } else if (remember) {
        m_laptopRemembered = scan.filesSeen;
    }
    m_laptopQueued = static_cast<int>(scan.entries.size());
    if (m_laptopQueued > 0) {
        emit outboxChanged();
    }
    pushEdits();
}

// ---------- CP154 BPM/key push (TAG_IN_MIXXX_PLAN step 4) ----------

void BoxSync::queueBpmKeyChanges() {
    const QString settingsPath = m_pConfig->getSettingsPath();
    if (m_libraryRoot.isEmpty()) {
        return; // no relpaths possible; the baseline stays, nothing is lost
    }
    boxsync::BpmKeyMap current;
    QHash<QString, QPair<QString, QString>> artistTitle;
    QHash<QString, TrackId> trackIds; // CP162
    {
        QSqlQuery query(m_pTrackCollectionManager->internalCollection()->database());
        if (!query.exec(QStringLiteral(
                    // CP237: by its place on the laptop, a stem that moves to the
                    // external drive is no new song. With two tracks for one stem the
                    // last one counts, that's the one with the file.
                    "SELECT %1, library.bpm, library.key_id, "
                    "library.artist, library.title, library.id FROM library "
                    "JOIN track_locations ON track_locations.id = library.location "
                    "WHERE library.mixxx_deleted = 0 AND %2 "
                    "ORDER BY track_locations.fs_deleted DESC")
                                .arg(mixxx::drivestems::laptopPathColumn(),
                                        mixxx::drivestems::hereOrAwayCondition()))) {
            kLogger.warning() << "BPM/key query failed:" << query.lastError().text();
            m_bpmKeyProblem = tr("could not read BPM/key from the library");
            return;
        }
        while (query.next()) {
            const QString location = query.value(0).toString();
            const double bpm = query.value(1).toDouble();
            const auto keyId = static_cast<mixxx::track::io::key::ChromaticKey>(
                    query.value(2).toInt());
            QString key;
            if (keyId > mixxx::track::io::key::INVALID &&
                    keyId <= mixxx::track::io::key::B_MINOR) {
                key = KeyUtils::keyToString(keyId, KeyUtils::KeyNotation::ID3v2);
            }
            current.insert(location, boxsync::BpmKey{bpm > 0 ? bpm : 0, key});
            artistTitle.insert(location, {query.value(3).toString(), query.value(4).toString()});
            trackIds.insert(location, TrackId(query.value(5)));
        }
    }
    boxsync::BpmKeyMap baseline;
    if (!boxsync::readBpmKeyBaseline(settingsPath, &baseline)) {
        if (QFileInfo::exists(boxsync::bpmKeyBaselinePath(settingsPath))) {
            // unreadable: don't guess, don't overwrite (Andy can look at it)
            m_bpmKeyProblem = tr("the BPM/key baseline file is unreadable");
            return;
        }
        // First run: what Mixxx has now is the starting point, nothing is sent.
        m_bpmKeyBaselineCreated = boxsync::writeBpmKeyBaseline(settingsPath, current);
        kLogger.info() << "BPM/key baseline created:" << current.size() << "songs";
        return;
    }
    const QDateTime now = QDateTime::currentDateTime();
    QList<QJsonObject> entries;
    QHash<TrackId, double> ownBpms; // CP162: Andy changed it → his BPM → approved
    const auto bpmKeyChanges = boxsync::bpmKeyChanges(baseline, current);
    refreshDriveStems();
    for (const boxsync::BpmKeyChange& change : bpmKeyChanges) {
        if (!change.bpmHigh && !change.keyHigh &&
                m_driveStems.contains(mixxx::drivestems::pathKey(change.location))) {
            // CP237: only an analysis. The box may never have seen a stem that was
            // made for the drive, it would wait in the outbox for good.
            continue;
        }
        const QString relpath = boxsync::relpathOf(m_libraryRoot, change.location);
        if (relpath.isEmpty()) {
            continue; // the box can't know a file outside library_root
        }
        const auto names = artistTitle.value(change.location);
        entries.append(boxsync::makeBpmKeyEntry(change, relpath, names.first, names.second, now));
        if (change.hasBpm && change.bpmHigh) {
            const TrackId id = trackIds.value(change.location);
            if (id.isValid()) {
                ownBpms.insert(id, change.value.bpm);
            }
        }
    }
    if (!entries.isEmpty() &&
            !mixxx::trackedits::appendToOutbox(settingsPath, entries)) {
        // baseline untouched: the same changes are found again next sync
        m_bpmKeyProblem = tr("could not write BPM/key changes to the outbox");
        return;
    }
    // The outbox owns them now. A failed baseline write only means they are
    // queued again next time (the box takes the same value twice, a no-op).
    // Songs outside library_root keep moving with the baseline too.
    if (!boxsync::writeBpmKeyBaseline(settingsPath, current)) {
        kLogger.warning() << "could not save the BPM/key baseline";
    }
    if (auto* pStore = mixxx::bpmapproval::Store::instance();
            pStore && !ownBpms.isEmpty() && pStore->setApproved(ownBpms, true)) {
        m_bpmApprovedOwn = static_cast<int>(ownBpms.size());
    }
    m_bpmKeyQueued = static_cast<int>(entries.size());
    m_bpmKeyAdjusted = static_cast<int>(std::count_if(entries.cbegin(),
            entries.cend(),
            [](const QJsonObject& e) {
                return e.value(QStringLiteral("bpm_conf")).toString() == QStringLiteral("high") ||
                        e.value(QStringLiteral("key_conf")).toString() == QStringLiteral("high");
            }));
    if (m_bpmKeyQueued > 0) {
        kLogger.info() << "queued" << m_bpmKeyQueued << "BPM/key change(s)";
        emit outboxChanged();
    }
}

// ---------- CP153 push-first (TAG_IN_MIXXX_PLAN step 3) ----------

void BoxSync::pushEdits() {
    queueBpmKeyChanges();
    QStringList badLines;
    const QList<QJsonObject> outbox =
            mixxx::trackedits::readOutbox(m_pConfig->getSettingsPath(), &badLines);
    if (!badLines.isEmpty()) {
        kLogger.warning() << badLines.size() << "unreadable outbox line(s) kept as they are";
    }
    for (const QJsonObject& entry : outbox) {
        const QJsonObject wire = boxsync::wireEntry(entry, m_libraryRoot);
        if (wire.isEmpty()) {
            ++m_pushNoRelpath; // outside library_root: the box can't know the file
            continue;
        }
        m_outboxById.insert(wire.value(QStringLiteral("id")).toString(), entry);
        m_pushQueue.append(wire);
    }
    if (m_pushQueue.isEmpty()) {
        fetchBoxBpms();
        return;
    }
    kLogger.info() << "pushing" << m_pushQueue.size() << "tag edit(s) to the box";
    m_pushIndex = 0;
    pushNextBatch();
}

void BoxSync::pushNextBatch() {
    if (m_pushIndex >= m_pushQueue.size()) {
        finishPush(QString());
        return;
    }
    setState(State::Pushing,
            tr("Sending your tag edits to the box (%1 of %2)…")
                    .arg(m_pushIndex + 1)
                    .arg(m_pushQueue.size()));
    QJsonArray edits;
    QStringList ids;
    const int end = std::min(m_pushIndex + kPushBatch, static_cast<int>(m_pushQueue.size()));
    for (int i = m_pushIndex; i < end; ++i) {
        edits.append(m_pushQueue.at(i));
        ids << m_pushQueue.at(i).value(QStringLiteral("id")).toString();
    }
    QJsonObject body;
    body.insert(QStringLiteral("edits"), edits);
    QNetworkRequest request(QUrl(m_baseUrl + QStringLiteral("/api/edits")));
    request.setRawHeader("Authorization", "Bearer " + m_token);
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    request.setTransferTimeout(kPushTimeoutMs);
    QNetworkReply* pReply = m_pNetwork->post(request, QJsonDocument(body).toJson(QJsonDocument::Compact));
    connect(pReply, &QNetworkReply::finished, this, [this, pReply, ids, end] {
        pReply->deleteLater();
        const int status = pReply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray data = pReply->readAll();
        if (pReply->error() != QNetworkReply::NoError || status != 200) {
            const QString error = boxsync::pushErrorText(
                    status, static_cast<int>(pReply->error()), pReply->errorString());
            kLogger.warning() << "push failed:" << status << pReply->error()
                              << pReply->errorString() << QString::fromUtf8(data.left(300));
            finishPush(error);
            return;
        }
        QJsonParseError err;
        const QJsonObject answer = QJsonDocument::fromJson(data, &err).object();
        if (err.error != QJsonParseError::NoError) {
            finishPush(tr("unreadable answer from the box"));
            return;
        }
        boxsync::collectPushResults(answer, ids, &m_push);
        m_pushIndex = end;
        pushNextBatch();
    });
}

void BoxSync::refreshPendingEditPaths() {
    m_pendingEditPaths.clear();
    const auto unsynced = mixxx::trackedits::unsyncedLocations(m_pConfig->getSettingsPath());
    for (const QString& location : unsynced) {
        m_pendingEditPaths.insert(pendingKey(location));
    }
}

void BoxSync::finishPush(const QString& error) {
    const QString settingsPath = m_pConfig->getSettingsPath();
    if (!m_push.confirmed.isEmpty()) {
        // CP169 (C2): remember at once which box revs are ours - even if this sync
        // dies later, the next pull must not offer them back as box changes.
        m_ownRevs.unite(boxsync::ownRevsOf(m_push));
        saveState(m_lastRev);
    }
    if (!m_push.confirmed.isEmpty()) {
        const int moved = mixxx::trackedits::archiveConfirmed(
                settingsPath, m_push.confirmed, QDateTime::currentDateTime());
        if (moved < 0) {
            // Nothing left the outbox: re-sending is harmless (the box dedups by id).
            m_pushArchiveFailed = true;
            kLogger.warning() << "could not move confirmed edits to the archive";
        } else {
            m_pushArchived = moved;
        }
    }
    // The pending set from what is still in the outbox (also guards the pull below).
    refreshPendingEditPaths();
    if (!m_pushArchiveFailed) {
        // Mixxx rows := the box's result (its rules, its machine block), in outbox
        // order so the newest confirmed edit of a song wins. Songs with an edit still
        // waiting keep their local preview.
        QHash<QString, QJsonObject> newestByLocation;
        QSet<QString> tagsEdited;
        QSet<QString> energyEdited;
        for (const QJsonObject& wire : std::as_const(m_pushQueue)) {
            const QString id = wire.value(QStringLiteral("id")).toString();
            const auto it = m_push.confirmed.constFind(id);
            if (it == m_push.confirmed.constEnd()) {
                continue;
            }
            const QJsonObject entry = m_outboxById.value(id);
            const QString location = entry.value(QStringLiteral("location")).toString();
            if (!location.isEmpty()) {
                newestByLocation.insert(location, it.value());
                if (!entry.value(QStringLiteral("add")).toArray().isEmpty() ||
                        !entry.value(QStringLiteral("remove")).toArray().isEmpty() ||
                        !entry.value(QStringLiteral("rates")).toObject().isEmpty()) {
                    tagsEdited.insert(location);
                }
                if (entry.contains(QStringLiteral("energy"))) {
                    energyEdited.insert(location);
                }
            }
        }
        refreshDriveStems();
        for (auto it = newestByLocation.constBegin(); it != newestByLocation.constEnd(); ++it) {
            if (m_pendingEditPaths.contains(pendingKey(it.key())) || !isHere(it.key())) {
                continue;
            }
            const TrackPointer pTrack = getOrAddTrackAt(it.key());
            if (!pTrack) {
                continue;
            }
            // The box's values are the truth after the edit. An empty one counts only
            // for what was edited (his last tag removed): a sent BPM / key must not
            // clear the tags of a song the box has no tags for (audit 2026-12-24).
            QString comment = it.value().value(QStringLiteral("comment")).toString();
            QString grouping = it.value().value(QStringLiteral("grouping")).toString();
            if (comment.isEmpty() && !tagsEdited.contains(it.key())) {
                comment = pTrack->getComment();
            }
            if (grouping.isEmpty() && !energyEdited.contains(it.key())) {
                grouping = pTrack->getGrouping();
            }
            if (pTrack->getComment() != comment || pTrack->getGrouping() != grouping) {
                pTrack->setComment(comment);
                pTrack->setGrouping(grouping);
                m_pTrackCollectionManager->saveTrack(pTrack);
            }
        }
    }
    if (!m_push.confirmed.isEmpty()) {
        emit outboxChanged();
    }
    refreshUnsyncedCount();
    kLogger.info() << "push:" << m_push.confirmed.size() << "confirmed," << m_push.problems.size()
                   << "not confirmed," << m_pushNoRelpath << "outside library_root";
    if (!error.isEmpty()) {
        const int left = static_cast<int>(m_pushQueue.size() - m_push.confirmed.size());
        // Andy 2026-12-03: push first, pull only after the box took the edits.
        // CP209 (Andy): ...unless he says "Download anyway" - songs with an edit
        // still in the outbox keep their version (m_pendingEditPaths guards the pull).
        m_pushFailed = true;
        m_pushError = error;
        m_pushUnsent = left;
        setState(State::Failed,
                tr("Could not send your tag edits to the box: %1.").arg(error) + QChar('\n') +
                        tr("%n edit(s) confirmed before that.", "", m_push.confirmed.size()) +
                        QChar(' ') +
                        tr("%n edit(s) stay in the outbox for the next sync.", "", left) +
                        QStringLiteral("\n\n") +
                        tr("Download from the box anyway? Songs you edited keep your "
                           "version; new songs, tags of other songs, side files and "
                           "playlists still come."));
        updateSummaryDetail();
        showDialog();
        return;
    }
    fetchBoxBpms();
}

// ---------- CP162 approved BPM (IDEA-27) ----------

void BoxSync::fetchBoxBpms() {
    if (!mixxx::bpmapproval::Store::instance() || m_libraryRoot.isEmpty()) {
        fetchBoxMarkers();
        return;
    }
    setState(State::Fetching, tr("Comparing BPMs with the box…"));
    QNetworkRequest request(QUrl(m_baseUrl + QStringLiteral("/api/bpms")));
    request.setRawHeader("Authorization", "Bearer " + m_token);
    request.setTransferTimeout(kStallTimeoutMs);
    QNetworkReply* pReply = m_pNetwork->get(request);
    connect(pReply, &QNetworkReply::finished, this, [this, pReply] {
        pReply->deleteLater();
        if (pReply->error() != QNetworkReply::NoError) {
            // An older box server has no /api/bpms: compared next time, the sync goes on.
            m_bpmApprovalProblem = pReply->errorString();
            kLogger.warning() << "box BPMs not compared:" << m_bpmApprovalProblem;
        } else {
            QHash<QString, double> box;
            const QJsonObject bpms = QJsonDocument::fromJson(pReply->readAll())
                                             .object()
                                             .value(QStringLiteral("bpms"))
                                             .toObject();
            for (auto it = bpms.constBegin(); it != bpms.constEnd(); ++it) {
                box.insert(it.key(), it.value().toDouble());
            }
            approveFromBox(box);
        }
        fetchBoxMarkers();
    });
}

// ---------- CP181 AUTO MARKERS (Andy) ----------

void BoxSync::fetchBoxMarkers() {
    if (m_libraryRoot.isEmpty()) {
        fetchChanges(m_ignored.fetchSince(m_lastRev));
        return;
    }
    setState(State::Fetching, tr("Placing suggested markers…"));
    // chorus=1: the box sends choruses only to a Mixxx that asks for them, older
    // versions would take them for tempo changes.
    QNetworkRequest request(QUrl(m_baseUrl + QStringLiteral("/api/markers?chorus=1")));
    request.setRawHeader("Authorization", "Bearer " + m_token);
    request.setTransferTimeout(kStallTimeoutMs);
    QNetworkReply* pReply = m_pNetwork->get(request);
    connect(pReply, &QNetworkReply::finished, this, [this, pReply] {
        pReply->deleteLater();
        if (pReply->error() != QNetworkReply::NoError) {
            // An older box server has no /api/markers: placed next time, the sync goes on.
            m_autoMarkerProblem = pReply->errorString();
            kLogger.warning() << "box marker suggestions not loaded:" << m_autoMarkerProblem;
        } else {
            QHash<QString, QJsonArray> box;
            const QJsonObject markers = QJsonDocument::fromJson(pReply->readAll())
                                                .object()
                                                .value(QStringLiteral("markers"))
                                                .toObject();
            for (auto it = markers.constBegin(); it != markers.constEnd(); ++it) {
                box.insert(it.key(), it.value().toArray());
            }
            planAutoMarkerSongs(box);
        }
        placeMarkerBatch();
    });
}

void BoxSync::planAutoMarkerSongs(const QHash<QString, QJsonArray>& boxMarkers) {
    namespace bg = mixxx::bargrid;
    if (boxMarkers.isEmpty()) {
        return;
    }
    QSqlDatabase db = m_pTrackCollectionManager->internalCollection()->database();
    QSqlQuery query(db);
    // Own table (DB rule 2026-12-05: andy_ tables pre-approved, official tables untouched).
    // Every suggestion placed once is remembered: confirmed, kept or deleted, it never comes back.
    if (!query.exec(QStringLiteral(
                "CREATE TABLE IF NOT EXISTS andy_auto_marker_placed ("
                "track_id INTEGER NOT NULL, suggestion TEXT NOT NULL, placed_at TEXT, "
                "PRIMARY KEY (track_id, suggestion))"))) {
        m_autoMarkerProblem = query.lastError().text();
        return;
    }
    if (query.exec(QStringLiteral("SELECT track_id, suggestion FROM andy_auto_marker_placed"))) {
        while (query.next()) {
            m_placedMarkerKeys[query.value(0).toInt()].insert(query.value(1).toString());
        }
    }
    moveAutoMarkersToBankTwo(m_placedMarkerKeys);
    if (!query.exec(QStringLiteral(
                "SELECT library.id, %1 FROM library "
                "JOIN track_locations ON track_locations.id = library.location "
                "WHERE library.mixxx_deleted = 0 AND track_locations.fs_deleted = 0")
                            .arg(mixxx::drivestems::laptopPathColumn()))) {
        m_autoMarkerProblem = query.lastError().text();
        return;
    }
    while (query.next()) {
        const auto it = boxMarkers.constFind(
                boxsync::relpathOf(m_libraryRoot, query.value(1).toString()));
        if (it == boxMarkers.constEnd()) {
            continue;
        }
        MarkerSong song{TrackId(query.value(0)), {}};
        const QSet<QString> placed = m_placedMarkerKeys.value(song.id.toVariant().toInt());
        bool anyNew = false;
        for (const QJsonValue& value : it.value()) {
            const QJsonObject point = value.toObject();
            const bg::MarkerKind kind =
                    bg::autoMarkerKindOf(point.value(QStringLiteral("kind")).toString());
            if (kind == bg::MarkerKind::None) {
                continue; // something newer than this version
            }
            song.suggestions.append(bg::AutoMarkerSuggestion{kind,
                    point.value(QStringLiteral("sec")).toDouble(),
                    point.value(QStringLiteral("detail")).toString()});
            anyNew = anyNew || !placed.contains(bg::autoMarkerKey(song.suggestions.constLast()));
        }
        if (anyNew) { // nothing new: don't even load the track
            m_markerSongs.append(song);
        }
    }
}

void BoxSync::placeMarkerBatch() {
    const int total = static_cast<int>(m_markerSongs.size());
    const int end = std::min(m_markerIndex + kMarkerBatch, total);
    for (; m_markerIndex < end; ++m_markerIndex) {
        const MarkerSong& song = m_markerSongs.at(m_markerIndex);
        placeMarkersOn(song.id, song.suggestions);
    }
    if (m_markerIndex < total) {
        setState(State::Fetching,
                tr("Placing suggested markers… song %1 of %2").arg(m_markerIndex).arg(total));
        QTimer::singleShot(0, this, &BoxSync::placeMarkerBatch);
        return;
    }
    if (total > 0) {
        kLogger.info() << "auto markers:" << m_autoMarkersPlaced << "placed on"
                       << m_autoMarkerTracks << "tracks," << m_autoMarkersNoFreePad
                       << "without a free pad";
    }
    m_markerSongs.clear();
    m_markerIndex = 0;
    fetchChanges(m_ignored.fetchSince(m_lastRev));
}

void BoxSync::placeMarkersOn(
        TrackId trackId, const QList<mixxx::bargrid::AutoMarkerSuggestion>& suggestions) {
    namespace bg = mixxx::bargrid;
    const QSqlDatabase db = m_pTrackCollectionManager->internalCollection()->database();
    // Pads 1–8 stay Andy's (N3 2026-12-08: "pad nine and onwards", 5–8 only when
    // 9–16 are full); mixxx.cfg [BoxSync] auto_marker_first_pad can move it.
    const int firstSlot = std::clamp(
            m_pConfig->getValue(ConfigKey(QStringLiteral("[BoxSync]"),
                                        QStringLiteral("auto_marker_first_pad")),
                    bg::kAutoMarkerFirstSlot + 1) -
                    1,
            0,
            bg::kAutoMarkerSlotCount - 1);
    const QSet<QString> placed = m_placedMarkerKeys.value(trackId.toVariant().toInt());
    // Through the Track object: a deck that has the song loaded shows it at once.
    const TrackPointer pTrack = m_pTrackCollectionManager->getTrackById(trackId);
    const double sampleRate = pTrack ? pTrack->getSampleRate().toDouble() : 0.0;
    if (!pTrack || sampleRate <= 0) {
        return; // not analysed yet: tried again next sync
    }
    QList<bg::ExistingHotcue> existing;
    const auto cues = pTrack->getCuePoints();
    for (const CuePointer& pCue : cues) {
        if (!pCue || pCue->getHotCue() < 0) {
            continue;
        }
        const auto position = pCue->getPosition();
        existing.append(bg::ExistingHotcue{pCue->getHotCue(),
                pCue->getType() == mixxx::CueType::HotCue ? bg::changeKindOf(pCue->getLabel())
                                                          : bg::MarkerKind::None,
                position.isValid() ? position.value() / sampleRate : 0.0,
                pCue->getType() == mixxx::CueType::HotCue &&
                        bg::hasMarkerKind(pCue->getLabel(), bg::MarkerKind::Chorus)});
    }
    // N2: hotcues 1–16 are one set per song (original ↔ stem) — a pad taken on
    // the counterpart is taken here too, the marker is mirrored there below.
    const TrackId counterpartId = mixxx::stemoriginal::findCounterpartTrackId(db,
            *pTrack,
            mixxx::stemoriginal::isStemFileLocation(pTrack->getLocation())
                    ? mixxx::stemoriginal::Counterpart::Original
                    : mixxx::stemoriginal::Counterpart::Stem);
    const TrackPointer pCounterpart = counterpartId.isValid()
            ? m_pTrackCollectionManager->getTrackById(counterpartId)
            : TrackPointer();
    if (pCounterpart) {
        const auto counterpartCues = pCounterpart->getCuePoints();
        for (const CuePointer& pCue : counterpartCues) {
            if (pCue && pCue->getHotCue() >= 0) {
                existing.append(bg::ExistingHotcue{
                        pCue->getHotCue(), bg::MarkerKind::None, -1000.0});
            }
        }
    }
    const mixxx::BeatsPointer pBeats = pTrack->getBeats();
    const auto snap = [&](double seconds) {
        if (!pBeats) {
            return seconds;
        }
        const auto beat = pBeats->findClosestBeat(mixxx::audio::FramePos(seconds * sampleRate));
        return beat.isValid() ? beat.value() / sampleRate : seconds;
    };
    const bg::AutoMarkerPlan plan =
            bg::planAutoMarkers(suggestions, existing, placed, snap, firstSlot);
    m_autoMarkersNoFreePad += plan.noFreePad;
    m_autoMarkersFallback += plan.fallback;
    QStringList done;
    QList<int> placedSlots;
    for (const bg::AutoMarkerPlacement& placement : plan.placements) {
        const CuePointer pCue = pTrack->createAndAddCue(mixxx::CueType::HotCue,
                placement.slot,
                mixxx::audio::FramePos(placement.seconds * sampleRate),
                mixxx::audio::kInvalidFramePos,
                bg::markerColor(placement.suggestion.kind).value_or(bg::kNoTypeColor));
        if (!pCue) {
            continue;
        }
        pCue->setLabel(placement.label);
        placedSlots.append(placement.slot);
        done.append(bg::autoMarkerKey(placement.suggestion));
        if (placement.suggestion.kind == bg::MarkerKind::KeyChange) {
            ++m_keyMarkersPlaced;
        } else if (placement.suggestion.kind == bg::MarkerKind::Chorus) {
            ++m_chorusMarkersPlaced;
        }
    }
    // Already marked by hand near the point = handled too: never offered again.
    for (const auto& suggestion : suggestions) {
        const QString key = bg::autoMarkerKey(suggestion);
        if (!placed.contains(key) && !done.contains(key)) {
            const bool noPad = std::none_of(plan.placements.cbegin(),
                                       plan.placements.cend(),
                                       [&](const auto& p) {
                                           return bg::autoMarkerKey(p.suggestion) == key;
                                       }) &&
                    plan.noFreePad > 0;
            if (!noPad) {
                done.append(key);
            }
        }
    }
    // The song first: a marker that counts as placed is never offered again, and until the
    // song is let go (its stem may be measured first) a crash would lose it.
    if (!placedSlots.isEmpty() &&
            m_pTrackCollectionManager->saveTrack(pTrack) ==
                    TrackCollectionManager::SaveTrackResult::Failed) {
        kLogger.warning() << "suggested markers not saved, offered again:"
                          << pTrack->getLocation();
        return;
    }
    // One transaction, the first choruses are thousands of rows.
    ScopedTransaction transaction(db);
    QSqlQuery insert(db);
    insert.prepare(QStringLiteral(
            "INSERT OR IGNORE INTO andy_auto_marker_placed (track_id, suggestion, placed_at) "
            "VALUES (?, ?, ?)"));
    for (const QString& key : std::as_const(done)) {
        insert.bindValue(0, trackId.toVariant());
        insert.bindValue(1, key);
        insert.bindValue(2, QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
        insert.exec();
    }
    transaction.commit();
    if (!plan.placements.isEmpty()) {
        m_autoMarkersPlaced += static_cast<int>(plan.placements.size());
        ++m_autoMarkerTracks;
    }
    // N2: same markers on the stem, moved by the audio offset (into pads free there).
    auto* pFollower = mixxx::stempair::Follower::instance();
    // CP237: without one it may be on the external drive that's away, it gets them later.
    if (pFollower && !placedSlots.isEmpty()) {
        pFollower->shareHotcues(pTrack, placedSlots, true, false, true);
    }
}

void BoxSync::moveAutoMarkersToBankTwo(const QHash<int, QSet<QString>>& placedKeys) {
    namespace bg = mixxx::bargrid;
    namespace so = mixxx::stemoriginal;
    const ConfigKey doneKey(QStringLiteral("[BoxSync]"), QStringLiteral("auto_markers_bank2_moved"));
    if (m_pConfig->getValue(doneKey, 0) != 0 || placedKeys.isEmpty()) {
        m_pConfig->setValue(doneKey, 1);
        return;
    }
    const QSqlDatabase db = m_pTrackCollectionManager->internalCollection()->database();
    auto takenOf = [](const Track& track) {
        QSet<int> taken;
        const auto cues = track.getCuePoints();
        for (const CuePointer& pCue : cues) {
            if (pCue && pCue->getHotCue() >= 0) {
                taken.insert(pCue->getHotCue());
            }
        }
        return taken;
    };
    QList<int> mirror;
    for (auto it = placedKeys.constBegin(); it != placedKeys.constEnd(); ++it) {
        const TrackPointer pTrack = m_pTrackCollectionManager->getTrackById(TrackId(QVariant(it.key())));
        const double sampleRate = pTrack ? pTrack->getSampleRate().toDouble() : 0.0;
        if (!pTrack || sampleRate <= 0) {
            continue;
        }
        const TrackId counterpartId = so::findCounterpartTrackId(db,
                *pTrack,
                so::isStemFileLocation(pTrack->getLocation()) ? so::Counterpart::Original
                                                              : so::Counterpart::Stem);
        const TrackPointer pCounterpart = counterpartId.isValid()
                ? m_pTrackCollectionManager->getTrackById(counterpartId)
                : TrackPointer();
        mirror.clear();
        for (int from = bg::kAutoMarkerFallbackSlot; from < bg::kAutoMarkerFirstSlot; ++from) {
            const CuePointer pCue = pTrack->findHotcueByIndex(from);
            if (!pCue || pCue->getType() != mixxx::CueType::HotCue) {
                continue;
            }
            const auto position = pCue->getPosition();
            if (!position.isValid() ||
                    !bg::isPlacedAutoMarker(bg::changeKindOf(pCue->getLabel()),
                            position.value() / sampleRate,
                            it.value())) {
                continue; // his own cue: stays where he put it
            }
            QList<QSet<int>> taken{takenOf(*pTrack)};
            if (pCounterpart) {
                taken.append(takenOf(*pCounterpart));
            }
            const int to = bg::firstFreeSlot(taken);
            if (to < 0 || !so::moveHotcueSlot(*pTrack, from, to)) {
                ++m_autoMarkersNotMoved;
                continue;
            }
            ++m_autoMarkersMoved;
            if (!pCounterpart) {
                continue;
            }
            // The counterpart's copy of the same marker moves along in its own file
            // (no offset needed); without one it gets a copy below.
            const CuePointer pTwin = pCounterpart->findHotcueByIndex(from);
            if (!(pTwin && pTwin->getLabel() == pCue->getLabel() &&
                        so::moveHotcueSlot(*pCounterpart, from, to))) {
                mirror.append(to);
            }
        }
        auto* pFollower = mixxx::stempair::Follower::instance();
        if (pCounterpart && pFollower && !mirror.isEmpty()) {
            pFollower->shareHotcues(pTrack, mirror, true);
        }
    }
    kLogger.info() << "auto markers moved to pads 9+:" << m_autoMarkersMoved << "- not moved:"
                   << m_autoMarkersNotMoved;
    m_pConfig->setValue(doneKey, 1);
}

void BoxSync::approveFromBox(const QHash<QString, double>& boxHighBpms) {
    namespace ba = mixxx::bpmapproval;
    ba::Store* pStore = ba::Store::instance();
    if (!pStore || boxHighBpms.isEmpty()) {
        return;
    }
    QList<ba::TrackBpm> tracks;
    QSqlQuery query(m_pTrackCollectionManager->internalCollection()->database());
    if (!query.exec(QStringLiteral(
                "SELECT library.id, %1, library.bpm, "
                "library.artist, library.title FROM library "
                "JOIN track_locations ON track_locations.id = library.location "
                "WHERE library.mixxx_deleted = 0 AND track_locations.fs_deleted = 0 "
                "AND library.bpm > 0")
                            .arg(mixxx::drivestems::laptopPathColumn()))) {
        m_bpmApprovalProblem = query.lastError().text();
        return;
    }
    while (query.next()) {
        const QString artist = query.value(3).toString();
        const QString title = query.value(4).toString();
        tracks.append(ba::TrackBpm{TrackId(query.value(0)),
                boxsync::relpathOf(m_libraryRoot, query.value(1).toString()),
                query.value(2).toDouble(),
                artist.isEmpty() ? title : artist + QStringLiteral(" - ") + title});
    }
    // Mixxx's own value is stored - its BPM is never changed here (Andy 2026-12-05).
    const ba::AutoApproveResult result = ba::autoApprove(tracks, boxHighBpms, pStore->entries());
    if (!result.approve.isEmpty()) {
        if (pStore->setApproved(result.approve, true)) {
            m_bpmApprovedAuto = static_cast<int>(result.approve.size());
        } else {
            m_bpmApprovalProblem = tr("could not save the approvals");
        }
    }
    m_bpmMismatches = result.mismatches;
    // The full list to work through (the summary shows the first lines).
    QSaveFile file(QDir(m_pConfig->getSettingsPath())
                    .filePath(QStringLiteral("track_edits/bpm_mismatches.txt")));
    if (QDir().mkpath(QFileInfo(file.fileName()).absolutePath()) &&
            file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        file.write(m_bpmMismatches.join(QChar('\n')).toUtf8());
        file.write("\n");
        file.commit();
    }
    kLogger.info() << "BPM approval vs box:" << m_bpmApprovedAuto << "approved,"
                   << result.alreadyApproved << "already," << result.keptRemoved
                   << "removed by hand," << m_bpmMismatches.size() << "differ";
}

void BoxSync::fetchChanges(qint64 since) {
    setState(State::Fetching, tr("Fetching tag changes from the box…"));
    QUrl url(m_baseUrl + QStringLiteral("/api/changes"));
    QUrlQuery query;
    query.addQueryItem(QStringLiteral("since"), QString::number(since));
    query.addQueryItem(QStringLiteral("limit"), QString::number(kPageSize));
    url.setQuery(query);
    QNetworkRequest request(url);
    request.setRawHeader("Authorization", "Bearer " + m_token);
    request.setTransferTimeout(kStallTimeoutMs);
    QNetworkReply* pReply = m_pNetwork->get(request);
    connect(pReply, &QNetworkReply::finished, this, [this, pReply] {
        pReply->deleteLater();
        if (pReply->error() != QNetworkReply::NoError) {
            setState(State::Failed, tr("Lost the box while fetching: %1").arg(pReply->errorString()));
            return;
        }
        const QJsonObject obj = QJsonDocument::fromJson(pReply->readAll()).object();
        m_serverRev = obj.value(QStringLiteral("rev")).toInteger();
        const auto songs = obj.value(QStringLiteral("songs")).toArray();
        for (const auto& song : songs) {
            m_songs.append(song.toObject());
        }
        m_fileChangedSongIds.unite(
                boxsync::songIdsWithChangedFiles(obj.value(QStringLiteral("files")).toArray()));
        if (obj.value(QStringLiteral("more")).toBool()) {
            fetchChanges(obj.value(QStringLiteral("next")).toInteger());
            return;
        }
        kLogger.info() << m_songs.size() << "changed songs since rev" << m_lastRev
                       << "→ box rev" << m_serverRev;
        m_ignored.dropReread(&m_songs, m_lastRev);
        fetchControllerInfo(); // CP196: a newer controller joins the pull question
    });
}

// ---------- CP196 (M3) controller pair + Clawy's playlists ----------

void BoxSync::fetchControllerInfo() {
    QNetworkRequest request(QUrl(m_baseUrl + QStringLiteral("/api/controller")));
    request.setRawHeader("Authorization", "Bearer " + m_token);
    request.setTransferTimeout(kStallTimeoutMs);
    QNetworkReply* pReply = m_pNetwork->get(request);
    connect(pReply, &QNetworkReply::finished, this, [this, pReply] {
        pReply->deleteLater();
        const int status = pReply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (pReply->error() != QNetworkReply::NoError || status != 200) {
            // older box server (404) or a hiccup: no controller offer this time
            kLogger.info() << "controller info not available:" << status << pReply->errorString();
            findMovedFiles();
            return;
        }
        const QJsonObject obj = QJsonDocument::fromJson(pReply->readAll()).object();
        m_controllerBoxVersion = obj.value(QStringLiteral("version")).toInt(-1);
        QString scriptName;
        const auto files = obj.value(QStringLiteral("files")).toArray();
        for (const auto& value : files) {
            const QJsonObject f = value.toObject();
            const QString name = f.value(QStringLiteral("name")).toString();
            const QByteArray sha = f.value(QStringLiteral("sha256")).toString().toLatin1().toLower();
            const qint64 size = static_cast<qint64>(f.value(QStringLiteral("size")).toDouble(-1));
            if (!boxsync::isSafeControllerFileName(name) || sha.size() != 64 || size < 0 ||
                    size > (4LL << 20)) {
                continue; // nothing the box says picks a path
            }
            if (name.endsWith(QStringLiteral(".js"))) {
                scriptName = name;
            }
            m_controllerFiles.append(SideFile{name, QString(), sha, size});
        }
        if (m_controllerBoxVersion <= 0 || scriptName.isEmpty()) {
            m_controllerFiles.clear();
            findMovedFiles();
            return;
        }
        QFile local(QDir(userMappingsPath(m_pConfig)).filePath(scriptName));
        m_controllerLocalVersion = local.open(QIODevice::ReadOnly)
                ? boxsync::controllerVersionOf(local.readAll())
                : -1;
        // Andy (Q3b): only when the box has a NEWER version.
        m_controllerOffer = m_controllerLocalVersion < m_controllerBoxVersion;
        kLogger.info() << "controller: box v" << m_controllerBoxVersion << "this computer v"
                       << m_controllerLocalVersion << (m_controllerOffer ? "→ offered" : "");
        findMovedFiles();
    });
}

// ---------- CP239 files that were moved on the box ----------

void BoxSync::findMovedFiles() {
    refreshDriveStems();
    const QList<boxsync::MovedFile> candidates = boxsync::movedCandidates(
            m_pTrackCollectionManager->internalCollection()->database(),
            m_songs,
            m_libraryRoot,
            &m_movesAtBothPlaces);
    // A stem that is only on the external drive stays where it is there. It still is this
    // file: not loaded again, its tags are kept up to date.
    for (const QJsonObject& song : std::as_const(m_songs)) {
        const auto files = song.value(QStringLiteral("files")).toArray();
        for (const auto& value : files) {
            const QJsonObject file = value.toObject();
            const QString newPath = boxsync::localPathInside(
                    m_libraryRoot, file.value(QStringLiteral("relpath")).toString());
            const auto oldRelpaths = file.value(QStringLiteral("old_paths")).toArray();
            for (const auto& oldRelpath : oldRelpaths) {
                const QString oldPath =
                        boxsync::localPathInside(m_libraryRoot, oldRelpath.toString());
                if (!newPath.isEmpty() && !isHere(newPath) &&
                        m_driveStems.contains(mixxx::drivestems::pathKey(oldPath))) {
                    m_oldPlaces.insert(mixxx::drivestems::pathKey(newPath), oldPath);
                }
            }
        }
    }
    if (candidates.isEmpty()) {
        planPull();
        return;
    }
    setState(State::Fetching, tr("Comparing files that were moved on the box…"));
    auto* pWatcher = new QFutureWatcher<QList<boxsync::MovedFile>>(this);
    connect(pWatcher,
            &QFutureWatcher<QList<boxsync::MovedFile>>::finished,
            this,
            [this, pWatcher] {
                pWatcher->deleteLater();
                m_moves = pWatcher->result();
                for (const auto& file : std::as_const(m_moves)) {
                    m_oldPlaces.insert(mixxx::drivestems::pathKey(file.newPath), file.oldPath);
                }
                planPull();
            });
    pWatcher->setFuture(QtConcurrent::run([candidates] {
        return boxsync::sameFileHere(candidates);
    }));
}

QString BoxSync::placeOf(const QString& localPath) const {
    const QString place =
            m_oldPlaces.value(mixxx::drivestems::pathKey(localPath), localPath);
    return isHere(place) ? place : QString();
}

void BoxSync::leaveMoveForNextSync(const boxsync::MovedFile& file) {
    ++m_movesLater;
    m_minFailedRev = std::min(m_minFailedRev, file.rev);
}

void BoxSync::moveBatch() {
    auto* pCollection = m_pTrackCollectionManager->internalCollection();
    const QSqlDatabase db = pCollection->database();
    const int end = std::min(m_moveIndex + kMoveBatch, static_cast<int>(m_moves.size()));
    QList<boxsync::MovedFile> files;
    QList<boxsync::MoveResult> results;
    QList<RelocatedTrack> relocated;
    for (; m_moveIndex < end; ++m_moveIndex) {
        const boxsync::MovedFile& file = m_moves.at(m_moveIndex);
        if (isOnADeck(file.oldPath)) { // the file is open
            m_movesInUse << file.name;
            leaveMoveForNextSync(file);
            continue;
        }
        const boxsync::MoveResult result = boxsync::moveFile(db, file);
        if (!result.moved) {
            kLogger.warning() << "not moved:" << file.oldPath << result.problem;
            ++m_failedMoves;
            leaveMoveForNextSync(file);
            continue;
        }
        kLogger.info() << "moved like on the box:" << file.oldPath << "->" << file.newPath;
        ++m_moved;
        m_oldPlaces.remove(mixxx::drivestems::pathKey(file.newPath));
        if (const auto it = m_declinedVersions.constFind(file.oldRelpath);
                it != m_declinedVersions.constEnd()) {
            const QString version = it.value();
            m_declinedVersions.erase(it);
            m_declinedVersions.insert(file.newRelpath, version);
        }
        if (result.trackId.isValid()) {
            relocated.append(RelocatedTrack(
                    TrackRef::fromFilePath(result.oldLocation, result.trackId),
                    TrackRef::fromFilePath(result.newLocation)));
        }
        files.append(file);
        results.append(result);
    }
    if (!boxsync::moveRememberedPaths(m_pConfig->getSettingsPath(), files, results)) {
        kLogger.warning() << "could not save the new paths in the sync files";
    }
    boxsync::tracksMoved(&pCollection->getTrackDAO(), relocated);
    updateUi();
    if (m_moveIndex < m_moves.size()) {
        QTimer::singleShot(0, this, &BoxSync::moveBatch);
        return;
    }
    if (m_moved > 0) {
        emit filesMovedHere();
        emit outboxChanged(); // the Unsynced list goes by path
    }
    loadFromBox();
}

void BoxSync::planPull() {
    // CP153 (Andy): after the push, ASK before loading anything from
    // the box - tags (KB) and new songs (GB) separately, so tags can come back on bad Wi-Fi.
    m_downloads.clear();
    m_pullTagSongs = 0;
    m_pullTagNames.clear();
    refreshDriveStems();
    // CP201: "Artist - Title" for the "Show songs" list (file name if the box has no tags).
    auto boxSongName = [](const QJsonObject& song, const QString& path) {
        const QString artist = song.value(QStringLiteral("artist")).toString().trimmed();
        const QString title = song.value(QStringLiteral("title")).toString().trimmed();
        if (artist.isEmpty() && title.isEmpty()) {
            return QFileInfo(path).fileName();
        }
        return artist.isEmpty() ? title : artist + QStringLiteral(" - ") + title;
    };
    for (const QJsonObject& song : std::as_const(m_songs)) {
        const qint64 songRev = song.value(QStringLiteral("rev")).toInteger();
        bool hasLocal = false;
        bool replaced = false; // CP232: has a question of its own (startReplaceCheck)
        bool moved = false;    // CP239: has a tick box of its own
        QString firstLocalPath;
        const auto files = song.value(QStringLiteral("files")).toArray();
        for (const auto& fileValue : files) {
            const QJsonObject file = fileValue.toObject();
            if (file.value(QStringLiteral("missing")).toInt() != 0) {
                continue;
            }
            const QString relpath = file.value(QStringLiteral("relpath")).toString();
            const QString localPath = boxsync::localPathInside(m_libraryRoot, relpath);
            if (localPath.isEmpty()) {
                // F1: never download or tag anything outside library_root.
                kLogger.warning() << "ignoring unsafe path from the box:" << relpath;
                continue;
            }
            boxsync::recoverOldFile(localPath); // CP232: a swap Mixxx never finished
            if (m_oldPlaces.contains(mixxx::drivestems::pathKey(localPath))) {
                m_ignored.arrived(relpath);
                hasLocal = true;
                moved = true;
                if (firstLocalPath.isEmpty()) {
                    firstLocalPath = localPath;
                }
            } else if (isHere(localPath)) {
                m_ignored.arrived(relpath);
                hasLocal = true;
                moved = moved || // CP240: just now, by his answer
                        m_movedToBox.contains(mixxx::drivestems::pathKey(localPath));
                replaced = replaced ||
                        !file.value(QStringLiteral("old_hashes")).toArray().isEmpty();
                if (firstLocalPath.isEmpty()) {
                    firstLocalPath = localPath;
                }
            } else if (!m_ignored.isIgnored(file)) {
                m_downloads.append(Download{file.value(QStringLiteral("id")).toInt(),
                        relpath,
                        boxSongName(song, localPath),
                        localPath,
                        file.value(QStringLiteral("size")).toInteger(),
                        song,
                        songRev,
                        file.value(QStringLiteral("rev")).toInteger(songRev)});
            }
        }
        if (!hasLocal) {
            continue;
        }
        // CP169 (Andy 2026-12-05, note C2): his own just-sent edits come back as new box
        // revs - not "changes from the box". Skipped only when loading them would change
        // nothing here (the push already put the box's values into the Mixxx rows).
        if (boxsync::isOwnRevEcho(song, m_ownRevs, m_fileChangedSongIds) &&
                !boxTagsWouldChangeLocal(song)) {
            ++m_echoSongs;
            continue;
        }
        if ((replaced || moved) && !boxTagsWouldChangeLocal(song)) {
            continue; // only its audio or its place changed, no tags to load
        }
        ++m_pullTagSongs;
        m_pullTagNames << boxSongName(song, firstLocalPath);
    }
    if (m_echoSongs > 0) {
        kLogger.info() << m_echoSongs << "own edit(s) came back from the box, not offered";
    }
    if (m_pullTagSongs == 0 && m_downloads.isEmpty() && m_moves.isEmpty() &&
            !m_controllerOffer) {
        startReplaceCheck(); // nothing new on the box (or only our own edits): no question
        return;
    }
    QString message;
    if (m_pullWithoutPush) {
        // CP209: "Download anyway" after a failed push.
        message = tr("This computer → box: %n edit(s) NOT sent, kept for the next sync "
                     "(those songs keep your version).",
                          "",
                          m_pushUnsent) +
                QChar('\n');
    } else if (!m_pushQueue.isEmpty()) {
        message = tr("This computer → box: %n tag edit(s) sent.", "", m_push.confirmed.size()) +
                QChar('\n');
    }
    message += (m_pullTagSongs == 0 && m_downloads.isEmpty() && m_moves.isEmpty())
            ? tr("Box → this computer: a new controller version is on the box.")
            : tr("Box → this computer: the box has changes made elsewhere. What should be "
                 "loaded now?");
    ensureDialog();
    // CP196 (Andy Q3b/c): ticked by default, so he notices his files get replaced.
    m_pControllerCheck->setText(m_controllerLocalVersion >= 0
                    ? tr("Install controller v%1 + reload (replaces your v%2, a backup is kept)")
                              .arg(m_controllerBoxVersion)
                              .arg(m_controllerLocalVersion)
                    : tr("Install controller v%1 + reload (a backup of your files is kept)")
                              .arg(m_controllerBoxVersion));
    m_pControllerCheck->setChecked(true);
    m_pPullTagsCheck->setText(
            tr("Tags changed on the box: %n song(s) on this computer", "", m_pullTagSongs) +
            tr(" (+ tag list, similarity and lyrics data if they changed)"));
    m_pPullTagsCheck->setChecked(true);
    m_pPullTagsCheck->setEnabled(m_pullTagSongs > 0);
    // CP201 (Andy 2026-12-09): ticked by default - untick it to skip the files
    // (was unticked since CP153).
    m_pPullFilesCheck->setChecked(true);
    updateNewSongs();
    m_pPullMovesCheck->setText(
            tr("Moved on the box: %n file(s), move them here too (cues, playlists and play "
               "history stay)",
                    "",
                    m_moves.size()));
    m_pPullMovesCheck->setChecked(true);
    {
        // CP201: the names behind the two counts, shown with "Show songs".
        QStringList lines;
        if (!m_pullTagNames.isEmpty()) {
            QStringList names = m_pullTagNames;
            names.sort(Qt::CaseInsensitive);
            lines << tr("Tags changed on the box (%n song(s)):", "", names.size());
            for (const QString& name : std::as_const(names)) {
                lines << QStringLiteral("  ") + name;
            }
        }
        if (!m_moves.isEmpty()) {
            QStringList names;
            for (const auto& file : std::as_const(m_moves)) {
                names << QStringLiteral("%1   (%2 → %3)")
                                 .arg(file.name, file.oldRelpath, file.newRelpath);
            }
            names.sort(Qt::CaseInsensitive);
            if (!lines.isEmpty()) {
                lines << QString();
            }
            lines << tr("Moved on the box (%n file(s)):", "", names.size());
            for (const QString& name : std::as_const(names)) {
                lines << QStringLiteral("  ") + name;
            }
        }
        m_pSongsList->setPlainText(lines.join(QChar('\n')));
        setSongsShown(false);
    }
    kLogger.info() << "pull question:" << m_pullTagSongs << "songs with tags,"
                   << m_downloads.size() << "downloads," << m_moves.size() << "moved files";
    setState(State::AwaitingPullChoice, message);
    showDialog();
}

bool BoxSync::applySongToLocalFile(const QJsonObject& song, const QString& localPath) {
    if (m_pendingEditPaths.contains(pendingKey(localPath))) {
        // CP152: tagged in Mixxx, not yet confirmed by the box - box values would
        // overwrite the edit in the Mixxx row (the outbox keeps it either way).
        kLogger.info() << "not pulling tags over pending Mixxx edits:" << localPath;
        return false;
    }
    const TrackPointer pTrack = getOrAddTrackAt(localPath);
    if (!pTrack) {
        return false;
    }
    bool changed = false;
    for (const auto& field : kFields) {
        if (boxFieldDiffers(song, *pTrack, field)) {
            ((*pTrack).*(field.set))(song.value(QLatin1String(field.name)).toString());
            changed = true;
        }
    }
    if (changed) {
        m_pTrackCollectionManager->saveTrack(pTrack);
    }
    return changed;
}

bool BoxSync::boxTagsWouldChangeLocal(const QJsonObject& song) {
    const auto files = song.value(QStringLiteral("files")).toArray();
    for (const auto& fileValue : files) {
        const QJsonObject file = fileValue.toObject();
        if (file.value(QStringLiteral("missing")).toInt() != 0) {
            continue;
        }
        const QString localPath = placeOf(boxsync::localPathInside(
                m_libraryRoot, file.value(QStringLiteral("relpath")).toString()));
        if (localPath.isEmpty() ||
                m_pendingEditPaths.contains(pendingKey(localPath))) {
            continue; // applySongToLocalFile() leaves these alone as well
        }
        // Audit 2026-12-06: look up only - this runs while planning, before Andy
        // answers the pull question, so it must not add files to the library.
        // A file that isn't in the library has no Mixxx row to compare with.
        const TrackId onDrive = m_driveStems.value(mixxx::drivestems::pathKey(localPath));
        const TrackPointer pTrack = onDrive.isValid()
                ? m_pTrackCollectionManager->getTrackById(onDrive)
                : m_pTrackCollectionManager->getTrackByRef(
                          TrackRef::fromFilePath(localPath));
        if (!pTrack) {
            continue;
        }
        for (const auto& field : kFields) {
            if (boxFieldDiffers(song, *pTrack, field)) {
                return true;
            }
        }
    }
    return false;
}

void BoxSync::refreshDriveStems() {
    m_driveStems = mixxx::drivestems::stemsOnlyOnDrive(
            m_pTrackCollectionManager->internalCollection()->database());
}

bool BoxSync::isHere(const QString& localPath) const {
    return m_driveStems.contains(mixxx::drivestems::pathKey(localPath)) ||
            QFileInfo::exists(localPath);
}

TrackPointer BoxSync::getOrAddTrackAt(const QString& localPath) const {
    // The drive first: with a copy on the laptop that no scan has seen yet it stays
    // this one track.
    const TrackId onDrive = m_driveStems.value(mixxx::drivestems::pathKey(localPath));
    return onDrive.isValid()
            ? m_pTrackCollectionManager->getTrackById(onDrive)
            : boxsync::getOrAddTrackOf(m_pTrackCollectionManager, localPath);
}

void BoxSync::applyBatch() {
    // Audit 2026-12-24: the pull question stays open next to Mixxx, so songs may have
    // been tagged since the push - those edits wait in the outbox now, don't cover them.
    refreshPendingEditPaths();
    refreshDriveStems(); // plugged in or out meanwhile
    // Tags only (CP153): the downloads were listed by planPull() already.
    const int end = std::min(m_applyIndex + kApplyBatch, static_cast<int>(m_songs.size()));
    for (; m_applyIndex < end; ++m_applyIndex) {
        const QJsonObject& song = m_songs.at(m_applyIndex);
        const auto files = song.value(QStringLiteral("files")).toArray();
        for (const auto& fileValue : files) {
            const QJsonObject file = fileValue.toObject();
            if (file.value(QStringLiteral("missing")).toInt() != 0) {
                continue;
            }
            const QString localPath = placeOf(boxsync::localPathInside(
                    m_libraryRoot, file.value(QStringLiteral("relpath")).toString()));
            if (!localPath.isEmpty() && applySongToLocalFile(song, localPath)) {
                ++m_updatedTracks;
            }
        }
    }
    updateUi();
    if (m_applyIndex < m_songs.size()) {
        QTimer::singleShot(0, this, &BoxSync::applyBatch);
        return;
    }
    if (m_downloads.isEmpty()) {
        startReplaceCheck();
        return;
    }
    setState(State::Downloading, tr("Downloading new songs…"));
    downloadNext();
}

void BoxSync::acceptDownloads() {
    if (m_state == State::Failed && m_pushFailed) {
        // CP209 "Download anyway": the edits stay in the outbox, the pull goes on.
        m_pushFailed = false;
        m_pullWithoutPush = true;
        kLogger.info() << "push failed, Andy chose to download anyway";
        fetchBoxBpms();
        return;
    }
    if (m_state == State::AwaitingPlaceChoice) {
        sendPlaces(m_placesHere, QStringLiteral("moves"));
        return;
    }
    if (m_state == State::AwaitingPullChoice) {
        m_installController =
                m_controllerOffer && m_pControllerCheck && m_pControllerCheck->isChecked();
        m_pullTags = m_pPullTagsCheck && m_pPullTagsCheck->isChecked();
        const bool files = m_pPullFilesCheck && m_pPullFilesCheck->isChecked();
        if (!files && !m_downloads.isEmpty()) {
            // offered again next sync
            m_declinedDownloads = static_cast<int>(m_downloads.size());
            for (const auto& dl : std::as_const(m_downloads)) {
                leaveForNextSync(dl);
            }
            m_downloads.clear();
        }
        if (!m_moves.isEmpty() && m_pPullMovesCheck && m_pPullMovesCheck->isChecked()) {
            setState(State::Moving, tr("Moving files like on the box…"));
            QTimer::singleShot(0, this, &BoxSync::moveBatch);
            return;
        }
        for (const auto& file : std::as_const(m_moves)) {
            leaveMoveForNextSync(file);
        }
        loadFromBox();
        return;
    }
    if (m_state == State::AwaitingReplaceChoice) {
        m_downloadsStopped = false; // (stopping the new songs doesn't stop these)
        setState(State::Replacing, tr("Replacing songs with the box version…"));
        replaceNext();
        return;
    }
    if (m_state == State::AwaitingUploadConsent) {
        setState(State::Uploading, tr("Uploading new files to the box…"));
        uploadNext();
        return;
    }
    if (m_state != State::AwaitingConsent) {
        return;
    }
    setState(State::Downloading, tr("Downloading new songs…"));
    downloadNext();
}

void BoxSync::loadFromBox() {
    if (m_pullTags) {
        setState(State::Applying, tr("Applying tags…"));
        QTimer::singleShot(0, this, &BoxSync::applyBatch);
    } else if (!m_downloads.isEmpty()) {
        m_pullDeclined = true; // tags: asked again next sync (last_rev stays)
        setState(State::Downloading, tr("Downloading new songs…"));
        downloadNext();
    } else {
        m_pullDeclined = true;
        startReplaceCheck();
    }
}

void BoxSync::onSecondaryButton() {
    if (m_state == State::AwaitingPlaceChoice) {
        // "Not now": the box is told where they are, but asks again next sync.
        m_placesLater = static_cast<int>(m_placesHere.size());
        sendPlaces(m_placesHere, QStringLiteral("later"));
        return; // the dialog stays: the pull question may follow
    }
    if (m_state == State::AwaitingPullChoice) {
        // "Not now": nothing from the box this time - tags and songs asked again next sync.
        m_installController = false; // CP196: the controller is offered again too
        m_nothingFromBox = true;     // CP232: replaced songs are asked again as well
        m_pullTags = false;
        m_pullDeclined = true;
        for (const auto& file : std::as_const(m_moves)) {
            leaveMoveForNextSync(file);
        }
        m_declinedDownloads = static_cast<int>(m_downloads.size());
        for (const auto& dl : std::as_const(m_downloads)) {
            leaveForNextSync(dl);
        }
        m_downloads.clear();
        startReplaceCheck();
        return; // the dialog stays: the upload question may follow
    }
    if (m_state == State::AwaitingConsent) {
        // "Not now": keep the tags, re-offer these songs on the next sync.
        m_declinedDownloads = static_cast<int>(m_downloads.size());
        for (const auto& dl : std::as_const(m_downloads)) {
            leaveForNextSync(dl);
        }
        m_downloads.clear();
        startReplaceCheck();
        return; // the dialog stays: the upload question may follow
    }
    if (m_state == State::AwaitingReplaceChoice) {
        // "Not now": his files stay, asked again next sync ("Keep mine" = never again)
        m_replacesLater = static_cast<int>(m_replaces.size());
        for (const auto& song : std::as_const(m_replaces)) {
            leaveReplaceForNextSync(song);
        }
        m_replaces.clear();
        startUploadCheck();
        return; // the dialog stays: the upload question may follow
    }
    if (m_state == State::AwaitingUploadConsent) {
        // "Not now": nothing to remember — still missing on the box = offered next sync.
        m_declinedUploads = static_cast<int>(m_uploads.size());
        m_uploads.clear();
        finish();
    }
    if (m_pDialog) {
        m_pDialog->hide();
    }
}

void BoxSync::leaveForNextSync(const Download& dl) {
    if (!m_ignored.isWantedAgain(dl.relpath)) { // (that list asks the box for it again)
        m_minFailedRev = std::min(m_minFailedRev, dl.songRev);
    }
    m_notLoadedPaths.insert(dl.localPath);
}

void BoxSync::stopDownloads() {
    if ((m_state != State::Downloading && m_state != State::Replacing) || m_downloadsStopped) {
        return;
    }
    if (m_state == State::Replacing) {
        kLogger.info() << "replacing stopped at song" << m_replaceIndex + 1 << "of"
                       << m_replaces.size();
    } else {
        kLogger.info() << "downloads stopped at song" << m_downloadIndex + 1 << "of"
                       << m_downloads.size();
    }
    m_downloadsStopped = true;
    if (m_pDownloadReply && m_pDownloadReply->isRunning()) {
        m_pDownloadReply->abort(); // its finished handler goes on with downloadNext()
    } // else: the next downloadNext() is queued already
}

void BoxSync::downloadNext() {
    if (m_downloadsStopped) {
        for (; m_downloadIndex < m_downloads.size(); ++m_downloadIndex) {
            ++m_declinedDownloads;
            leaveForNextSync(m_downloads.at(m_downloadIndex));
        }
    }
    if (m_downloadIndex >= m_downloads.size()) {
        startReplaceCheck();
        return;
    }
    const Download& dl = m_downloads.at(m_downloadIndex);
    if (QFileInfo::exists(dl.localPath)) { // appeared meanwhile → never overwrite
        ++m_skippedExisting;
        ++m_downloadIndex;
        QTimer::singleShot(0, this, &BoxSync::downloadNext);
        return;
    }
    QDir().mkpath(QFileInfo(dl.localPath).absolutePath());
    m_pDownloadFile = new QFile(dl.localPath + kPartSuffix);
    if (!m_pDownloadFile->open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        kLogger.warning() << "cannot write" << m_pDownloadFile->fileName();
        delete m_pDownloadFile;
        m_pDownloadFile = nullptr;
        ++m_failedDownloads;
        leaveForNextSync(dl);
        ++m_downloadIndex;
        QTimer::singleShot(0, this, &BoxSync::downloadNext);
        return;
    }
    QNetworkRequest request(QUrl(m_baseUrl + QStringLiteral("/api/file/") + QString::number(dl.fileId)));
    request.setRawHeader("Authorization", "Bearer " + m_token);
    request.setTransferTimeout(kStallTimeoutMs);
    m_pDownloadReply = m_pNetwork->get(request);
    QNetworkReply* pReply = m_pDownloadReply;
    connect(pReply, &QNetworkReply::readyRead, this, [this, pReply] {
        if (m_pDownloadFile) {
            m_pDownloadFile->write(pReply->readAll());
        }
    });
    connect(pReply, &QNetworkReply::downloadProgress, this, [this](qint64 received, qint64 total) {
        if (m_pDetailLabel && total > 0) {
            m_pDetailLabel->setText(tr("Song %1 of %2 — %3 of %4 MB")
                            .arg(m_downloadIndex + 1)
                            .arg(m_downloads.size())
                            .arg(received / 1048576.0, 0, 'f', 1)
                            .arg(total / 1048576.0, 0, 'f', 1));
        }
    });
    connect(pReply, &QNetworkReply::finished, this, [this, pReply] {
        pReply->deleteLater();
        const Download dl = m_downloads.at(m_downloadIndex);
        m_pDownloadFile->write(pReply->readAll());
        m_pDownloadFile->close();
        const bool ok = pReply->error() == QNetworkReply::NoError &&
                (dl.size <= 0 || m_pDownloadFile->size() == dl.size);
        if (ok && !QFileInfo::exists(dl.localPath) && m_pDownloadFile->rename(dl.localPath)) {
            ++m_downloaded;
            m_ignored.arrived(dl.relpath);
            applySongToLocalFile(dl.song, dl.localPath);
        } else {
            if (QFileInfo::exists(dl.localPath)) {
                ++m_skippedExisting; // someone put a file there meanwhile — leave it alone
            } else if (m_downloadsStopped) {
                ++m_declinedDownloads;
                leaveForNextSync(dl);
            } else {
                ++m_failedDownloads;
                leaveForNextSync(dl);
                kLogger.warning() << "download failed:" << dl.localPath << pReply->errorString();
            }
            m_pDownloadFile->remove();
        }
        delete m_pDownloadFile;
        m_pDownloadFile = nullptr;
        ++m_downloadIndex;
        updateUi();
        downloadNext();
    });
}

// ---------- CP232 songs whose audio was replaced on the box ----------

void BoxSync::startReplaceCheck() {
    const QList<boxsync::ReplacedSong> candidates = m_nothingFromBox
            ? QList<boxsync::ReplacedSong>()
            : boxsync::replacedCandidates(m_songs, m_libraryRoot, m_declinedVersions);
    if (candidates.isEmpty()) {
        startUploadCheck();
        return;
    }
    setState(State::CheckingReplaced, tr("Comparing songs that were replaced on the box…"));
    auto* pWatcher = new QFutureWatcher<QList<boxsync::ReplacedSong>>(this);
    connect(pWatcher,
            &QFutureWatcher<QList<boxsync::ReplacedSong>>::finished,
            this,
            [this, pWatcher] {
                pWatcher->deleteLater();
                askToReplace(pWatcher->result());
            });
    pWatcher->setFuture(QtConcurrent::run([candidates] {
        return boxsync::olderVersionsHere(candidates);
    }));
}

void BoxSync::askToReplace(const QList<boxsync::ReplacedSong>& songs) {
    QStringList lines;
    qint64 totalBytes = 0;
    int otherLength = 0;
    for (const auto& song : songs) {
        if (song.otherSampleRate) {
            // cues and beats are stored in samples: they would all sit at a wrong place
            m_replacesOtherRate << song.name;
            continue;
        }
        m_replaces.append(song);
        totalBytes += std::max<qint64>(song.size, 0);
        QString line = QStringLiteral("%1   (%2, %3 MB)")
                               .arg(song.name,
                                       QFileInfo(song.localPath).suffix(),
                                       QString::number(std::max<qint64>(song.size, 0) / 1048576.0,
                                               'f',
                                               1));
        if (song.otherLength) {
            ++otherLength;
            const QString seconds = QString::number(std::abs(song.secondsLonger), 'f', 1);
            line += QStringLiteral("   ⚠ ") +
                    (song.secondsLonger > 0 ? tr("%1 s longer, cues may be off").arg(seconds)
                                            : tr("%1 s shorter, cues may be off").arg(seconds));
        }
        lines << line;
    }
    if (m_replaces.isEmpty()) {
        startUploadCheck();
        return;
    }
    lines.sort(Qt::CaseInsensitive);
    QString message = tr("%n song(s) on this computer have a newer version on the box, %1 GB in "
                         "total. Replace your files with it? Cues, loops, beat grid, playlists "
                         "and play count stay.",
            "",
            static_cast<int>(m_replaces.size()))
                              .arg(totalBytes / 1073741824.0, 0, 'f', 2);
    if (otherLength > 0) {
        message += QChar('\n') +
                tr("⚠ %n of them with another length: the cues there may be off.", "", otherLength);
    }
    ensureDialog();
    m_pSongsList->setPlainText(lines.join(QChar('\n')));
    m_pSongsList->setVisible(true);
    m_pSongsButton->setText(tr("Hide songs"));
    m_pKeepButton->setText(tr("Keep mine"));
    m_pKeepButton->setToolTip(tr("Not asked again, unless the box gets yet another version"));
    kLogger.info() << m_replaces.size() << "songs were replaced on the box," << totalBytes
                   << "bytes — asking";
    setState(State::AwaitingReplaceChoice, message);
    showDialog();
}

void BoxSync::keepMine() {
    if (m_state == State::AwaitingPlaceChoice) {
        m_placesKept = static_cast<int>(m_placesHere.size());
        sendPlaces(m_placesHere, QStringLiteral("keep"));
        return;
    }
    if (m_state != State::AwaitingReplaceChoice) {
        return;
    }
    for (const auto& song : std::as_const(m_replaces)) {
        m_declinedVersions.insert(song.relpath, QString::fromLatin1(song.newHash));
    }
    m_replacesKept = static_cast<int>(m_replaces.size());
    m_replaces.clear();
    startUploadCheck();
}

void BoxSync::leaveReplaceForNextSync(const boxsync::ReplacedSong& song) {
    m_minFailedRev = std::min(m_minFailedRev, song.songRev);
}

bool BoxSync::isOnADeck(const QString& localPath) const {
    if (!m_loadedTracksProvider) {
        return false;
    }
    const TrackPointerList tracks = m_loadedTracksProvider();
    const QString key = pendingKey(localPath);
    return std::any_of(tracks.cbegin(), tracks.cend(), [&key](const TrackPointer& pTrack) {
        return pTrack && pendingKey(pTrack->getLocation()) == key;
    });
}

void BoxSync::replaceNext() {
    if (m_downloadsStopped) {
        for (; m_replaceIndex < m_replaces.size(); ++m_replaceIndex) {
            ++m_replacesLater;
            leaveReplaceForNextSync(m_replaces.at(m_replaceIndex));
        }
    }
    if (m_replaceIndex >= m_replaces.size()) {
        startUploadCheck();
        return;
    }
    const boxsync::ReplacedSong& song = m_replaces.at(m_replaceIndex);
    const auto skip = [this] {
        leaveReplaceForNextSync(m_replaces.at(m_replaceIndex));
        ++m_replaceIndex;
        QTimer::singleShot(0, this, &BoxSync::replaceNext);
    };
    if (isOnADeck(song.localPath)) {
        m_replacesOnDeck << song.name;
        skip();
        return;
    }
    m_pDownloadFile = new QFile(song.localPath + kPartSuffix);
    if (!m_pDownloadFile->open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        kLogger.warning() << "cannot write" << m_pDownloadFile->fileName();
        delete m_pDownloadFile;
        m_pDownloadFile = nullptr;
        ++m_failedReplaces;
        skip();
        return;
    }
    QNetworkRequest request(
            QUrl(m_baseUrl + QStringLiteral("/api/file/") + QString::number(song.fileId)));
    request.setRawHeader("Authorization", "Bearer " + m_token);
    request.setTransferTimeout(kStallTimeoutMs);
    m_pDownloadReply = m_pNetwork->get(request);
    QNetworkReply* pReply = m_pDownloadReply;
    connect(pReply, &QNetworkReply::readyRead, this, [this, pReply] {
        if (m_pDownloadFile) {
            m_pDownloadFile->write(pReply->readAll());
        }
    });
    connect(pReply, &QNetworkReply::downloadProgress, this, [this](qint64 received, qint64 total) {
        if (m_pDetailLabel && total > 0) {
            m_pDetailLabel->setText(tr("Song %1 of %2 — %3 of %4 MB")
                            .arg(m_replaceIndex + 1)
                            .arg(m_replaces.size())
                            .arg(received / 1048576.0, 0, 'f', 1)
                            .arg(total / 1048576.0, 0, 'f', 1));
        }
    });
    connect(pReply, &QNetworkReply::finished, this, [this, pReply] {
        pReply->deleteLater();
        const boxsync::ReplacedSong song = m_replaces.at(m_replaceIndex);
        m_pDownloadFile->write(pReply->readAll());
        m_pDownloadFile->close();
        const QString part = m_pDownloadFile->fileName();
        delete m_pDownloadFile;
        m_pDownloadFile = nullptr;
        QString problem;
        if (pReply->error() != QNetworkReply::NoError) {
            problem = pReply->errorString();
        } else if (isOnADeck(song.localPath)) { // loaded while it was downloading
            m_replacesOnDeck << song.name;
        } else if (boxsync::swapAudioFile(part, song.localPath, song.newHash, &problem)) {
            ++m_replaced;
            const TrackPointer pTrack = m_pTrackCollectionManager->getTrackByRef(
                    TrackRef::fromFilePath(song.localPath));
            if (pTrack) {
                auto* pCollection = m_pTrackCollectionManager->internalCollection();
                boxsync::renewAfterSwap(
                        pTrack, pCollection->getAnalysisDAO(), pCollection->database());
                m_pTrackCollectionManager->saveTrack(pTrack);
            }
            if (!boxsync::forgetLaptopFile(m_pConfig->getSettingsPath(), song.relpath)) {
                kLogger.warning() << "could not save the laptop file list";
            }
            kLogger.info() << "replaced with the box version:" << song.localPath;
            ++m_replaceIndex;
            updateUi();
            replaceNext();
            return;
        }
        // the old file is untouched
        QFile::remove(part);
        if (m_downloadsStopped) {
            replaceNext(); // counts this song and the rest
            return;
        }
        if (!problem.isEmpty()) {
            ++m_failedReplaces;
            kLogger.warning() << "not replaced:" << song.localPath << problem;
        }
        leaveReplaceForNextSync(song);
        ++m_replaceIndex;
        updateUi();
        replaceNext();
    });
}

void BoxSync::startUploadCheck() {
    setState(State::CheckingUploads, tr("Looking for new files on this computer…"));
    QSet<QString> oldPlaces; // CP239 / CP240: the box has them at another place
    for (const QString& path : std::as_const(m_oldPlaces)) {
        oldPlaces.insert(mixxx::drivestems::pathKey(path));
    }
    const QHash<QString, qint64> sizes = audioFilesHere();
    QJsonArray files;
    for (auto it = sizes.constBegin(); it != sizes.constEnd(); ++it) {
        if (oldPlaces.contains(mixxx::drivestems::pathKey(
                    m_libraryRoot + QChar('/') + it.key()))) {
            continue;
        }
        files.append(QJsonObject{{QStringLiteral("relpath"), it.key()},
                {QStringLiteral("size"), it.value()}});
    }
    kLogger.info() << files.size() << "audio files under library_root — asking the box which are new";
    QJsonObject body;
    body.insert(QStringLiteral("files"), files);
    QNetworkRequest request(QUrl(m_baseUrl + QStringLiteral("/api/missing")));
    request.setRawHeader("Authorization", "Bearer " + m_token);
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    request.setTransferTimeout(kStallTimeoutMs);
    QNetworkReply* pReply = m_pNetwork->post(request, QJsonDocument(body).toJson(QJsonDocument::Compact));
    connect(pReply, &QNetworkReply::finished, this, [this, pReply, sizes] {
        pReply->deleteLater();
        const int status = pReply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (pReply->error() != QNetworkReply::NoError || status != 200) {
            // an older box server without /api/missing (404) or a hiccup: tags are done, just skip
            kLogger.warning() << "upload check failed:" << status << pReply->errorString();
            finish();
            return;
        }
        const QJsonObject obj = QJsonDocument::fromJson(pReply->readAll()).object();
        m_uploads.clear();
        qint64 totalBytes = 0;
        const auto missing = obj.value(QStringLiteral("missing")).toArray();
        for (const auto& value : missing) {
            const QString relpath = value.toString();
            if (!sizes.contains(relpath)) {
                continue;
            }
            const qint64 size = sizes.value(relpath);
            m_uploads.append(Upload{relpath, m_libraryRoot + QChar('/') + relpath, size});
            totalBytes += size;
        }
        const int rejected = static_cast<int>(obj.value(QStringLiteral("rejected")).toArray().size());
        if (rejected > 0) {
            kLogger.info() << rejected << "files refused by the box (names it doesn't accept)";
        }
        if (m_uploads.isEmpty()) {
            finish();
            return;
        }
        kLogger.info() << m_uploads.size() << "files to upload," << totalBytes << "bytes — asking";
        setState(State::AwaitingUploadConsent,
                tr("%n new file(s) on this computer that the box doesn't have, %1 GB in total. "
                   "Upload them to the box?",
                        "",
                        m_uploads.size())
                                .arg(totalBytes / 1073741824.0, 0, 'f', 2));
        if (m_pDetailLabel) {
            QStringList names;
            for (int i = 0; i < m_uploads.size() && i < 8; ++i) {
                names << m_uploads.at(i).relpath;
            }
            if (m_uploads.size() > 8) {
                names << tr("… and %n more", "", m_uploads.size() - 8);
            }
            m_pDetailLabel->setText(names.join(QChar('\n')));
        }
        showDialog();
    });
}

void BoxSync::uploadNext() {
    if (m_uploadIndex >= m_uploads.size()) {
        finish();
        return;
    }
    const Upload& up = m_uploads.at(m_uploadIndex);
    m_pUploadFile = new QFile(up.localPath);
    if (!m_pUploadFile->open(QIODevice::ReadOnly) || m_pUploadFile->size() != up.size) {
        kLogger.warning() << "cannot read (or changed meanwhile):" << up.localPath;
        delete m_pUploadFile;
        m_pUploadFile = nullptr;
        ++m_failedUploads;
        ++m_uploadIndex;
        QTimer::singleShot(0, this, &BoxSync::uploadNext);
        return;
    }
    // Percent-encode everything (also '+', '&', '#') so the box gets the exact relpath back.
    QUrl url(m_baseUrl + QStringLiteral("/api/upload"));
    url.setQuery(QStringLiteral("relpath=") +
                    QString::fromLatin1(QUrl::toPercentEncoding(up.relpath)) +
                    QStringLiteral("&size=") + QString::number(up.size),
            QUrl::StrictMode);
    QNetworkRequest request(url);
    request.setRawHeader("Authorization", "Bearer " + m_token);
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/octet-stream"));
    request.setHeader(QNetworkRequest::ContentLengthHeader, up.size);
    request.setTransferTimeout(kStallTimeoutMs);
    m_pUploadReply = m_pNetwork->put(request, m_pUploadFile);
    QNetworkReply* pReply = m_pUploadReply;
    connect(pReply, &QNetworkReply::uploadProgress, this, [this](qint64 sent, qint64 total) {
        if (m_pDetailLabel && total > 0) {
            m_pDetailLabel->setText(tr("File %1 of %2 — %3 of %4 MB")
                            .arg(m_uploadIndex + 1)
                            .arg(m_uploads.size())
                            .arg(sent / 1048576.0, 0, 'f', 1)
                            .arg(total / 1048576.0, 0, 'f', 1));
        }
    });
    connect(pReply, &QNetworkReply::finished, this, [this, pReply] {
        pReply->deleteLater();
        const Upload up = m_uploads.at(m_uploadIndex);
        const int status = pReply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QString result = QJsonDocument::fromJson(pReply->readAll())
                                       .object()
                                       .value(QStringLiteral("status"))
                                       .toString();
        if (status == 200 && result == QStringLiteral("stored")) {
            ++m_uploaded;
        } else if (status == 200 && result == QStringLiteral("duplicate")) {
            ++m_uploadDuplicates; // the box has this audio under another name
        } else if (status == 409) {
            ++m_uploadExisting;
        } else {
            ++m_failedUploads;
            kLogger.warning() << "upload failed:" << up.relpath << status << pReply->errorString();
        }
        delete m_pUploadFile;
        m_pUploadFile = nullptr;
        ++m_uploadIndex;
        updateUi();
        uploadNext();
    });
}

// ---------- CP145 side files ----------

QString BoxSync::sideFileLocalPath(const QString& name, const QString& target) const {
    if (target == QStringLiteral("settings")) {
        return QDir(m_pConfig->getSettingsPath()).filePath(name);
    }
    const auto [group, key] = sideFileConfigKey(name);
    if (!group.isEmpty()) {
        // Same lookup as the index that reads the file: configured path, else the
        // library directory that already holds one, else library_root.
        const QString found = SidecarPathMatcher::findFile(
                m_pConfig, m_pTrackCollectionManager, name, group, key);
        if (!found.isEmpty() && (QFileInfo::exists(found) ||
                                        !m_pConfig->getValue(ConfigKey(group, key)).isEmpty())) {
            return found;
        }
    }
    return QDir(m_libraryRoot).filePath(name);
}

void BoxSync::applyPendingSideFiles() {
    for (const QString& name : kSideFileNames) {
        const QString target = sideFileLocalPath(name,
                name == kSearchTagsName ? QStringLiteral("settings")
                                                          : QStringLiteral("libraryroot"));
        const QString parked = target + kNewSuffix;
        if (!QFile::exists(parked)) {
            continue;
        }
        if (replaceFile(parked, target)) {
            kLogger.info() << "side file swapped in at start:" << target;
        } else {
            kLogger.warning() << "side file still locked, stays parked:" << parked;
        }
    }
}

void BoxSync::startSideFiles() {
    setState(State::SideFiles, tr("Checking similarity data, lyrics and tag list…"));
    QNetworkRequest request(QUrl(m_baseUrl + QStringLiteral("/api/sidefiles")));
    request.setRawHeader("Authorization", "Bearer " + m_token);
    request.setTransferTimeout(kStallTimeoutMs);
    QNetworkReply* pReply = m_pNetwork->get(request);
    connect(pReply, &QNetworkReply::finished, this, [this, pReply] {
        pReply->deleteLater();
        const int status = pReply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (pReply->error() != QNetworkReply::NoError || status != 200) {
            // older box server (404) or a hiccup: not worth failing the sync for
            kLogger.warning() << "side file list failed:" << status << pReply->errorString();
            if (status != 404) {
                ++m_failedSideFiles;
            }
            startIncoming();
            return;
        }
        const QJsonArray files = QJsonDocument::fromJson(pReply->readAll())
                                         .object()
                                         .value(QStringLiteral("files"))
                                         .toArray();
        m_sideFiles.clear();
        for (const auto& value : files) {
            const QJsonObject f = value.toObject();
            const QString name = f.value(QStringLiteral("name")).toString();
            const QByteArray sha = f.value(QStringLiteral("sha256")).toString().toLatin1().toLower();
            const qint64 size = static_cast<qint64>(f.value(QStringLiteral("size")).toDouble(-1));
            if (!kSideFileNames.contains(name) || sha.size() != 64 || size < 0 ||
                    size > kMaxSideFileBytes) {
                continue; // whitelist + sanity: nothing the box says picks a path
            }
            const QString target = name == kSearchTagsName
                    ? QStringLiteral("settings")
                    : QStringLiteral("libraryroot");
            const QString localPath = sideFileLocalPath(name, target);
            const QString parked = localPath + kNewSuffix;
            if (sha256Hex(localPath) == sha ||
                    (QFile::exists(parked) && sha256Hex(parked) == sha)) {
                continue; // up to date (or already waiting for the restart)
            }
            m_sideFiles.append(SideFile{name, localPath, sha, size});
        }
        m_sideFileIndex = 0;
        downloadSideFileNext();
    });
}

void BoxSync::downloadSideFileNext() {
    if (m_sideFileIndex >= m_sideFiles.size()) {
        startIncoming(); // CP196
        return;
    }
    const SideFile sf = m_sideFiles.at(m_sideFileIndex);
    setState(State::SideFiles, tr("Updating %1…").arg(sf.name));
    QNetworkRequest request(QUrl(m_baseUrl + QStringLiteral("/api/sidefile/") + sf.name));
    request.setRawHeader("Authorization", "Bearer " + m_token);
    request.setTransferTimeout(kStallTimeoutMs);
    QNetworkReply* pReply = m_pNetwork->get(request);
    connect(pReply, &QNetworkReply::finished, this, [this, pReply, sf] {
        pReply->deleteLater();
        ++m_sideFileIndex;
        const int status = pReply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray data = pReply->readAll();
        const QByteArray gotSha = QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex();
        if (pReply->error() != QNetworkReply::NoError || status != 200 || gotSha != sf.sha256) {
            kLogger.warning() << "side file download failed:" << sf.name << status
                              << pReply->errorString() << "(sha ok:" << (gotSha == sf.sha256) << ")";
            ++m_failedSideFiles;
            downloadSideFileNext();
            return;
        }
        QDir().mkpath(QFileInfo(sf.localPath).absolutePath());
        const QString part = sf.localPath + kPartSuffix;
        QFile file(part);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate) ||
                file.write(data) != data.size() || !file.flush()) {
            kLogger.warning() << "cannot write" << part;
            file.remove();
            ++m_failedSideFiles;
            downloadSideFileNext();
            return;
        }
        file.close();
        if (replaceFile(part, sf.localPath)) {
            kLogger.info() << "side file updated:" << sf.localPath;
            m_sideFilesUpdated << sf.name;
        } else {
            // Locked (e.g. similarity index being read): park it, swap at the next start.
            QFile::remove(sf.localPath + kNewSuffix);
            if (QFile::rename(part, sf.localPath + kNewSuffix)) {
                kLogger.info() << "side file locked, parked until restart:" << sf.localPath;
                m_sideFilesParked << sf.name;
            } else {
                QFile::remove(part);
                ++m_failedSideFiles;
            }
        }
        downloadSideFileNext();
    });
}

void BoxSync::startIncoming() {
    setState(State::SideFiles, tr("Checking for playlists from Clawy…"));
    QNetworkRequest request(QUrl(m_baseUrl + QStringLiteral("/api/playlists")));
    request.setRawHeader("Authorization", "Bearer " + m_token);
    request.setTransferTimeout(kStallTimeoutMs);
    QNetworkReply* pReply = m_pNetwork->get(request);
    connect(pReply, &QNetworkReply::finished, this, [this, pReply] {
        pReply->deleteLater();
        const int status = pReply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (pReply->error() != QNetworkReply::NoError || status != 200) {
            if (status != 404) { // 404 = older box server: nothing to say
                m_incomingProblem = pReply->errorString();
            }
            installControllerNext();
            return;
        }
        const QList<boxsync::IncomingPlaylist> playlists = boxsync::parseIncomingPlaylists(
                QJsonDocument::fromJson(pReply->readAll()).object());
        m_incoming = boxsync::importIncomingPlaylists(
                m_pTrackCollectionManager,
                m_libraryRoot,
                playlists,
                m_notLoadedPaths,
                m_serverRev,
                m_oldPlaces);
        if (!m_incoming.problem.isEmpty()) {
            m_incomingProblem = m_incoming.problem;
        }
        if (m_incoming.delivered.isEmpty()) {
            installControllerNext();
            return;
        }
        QJsonArray ids;
        for (const qint64 id : std::as_const(m_incoming.delivered)) {
            ids.append(id);
        }
        QNetworkRequest ack(QUrl(m_baseUrl + QStringLiteral("/api/playlists/delivered")));
        ack.setRawHeader("Authorization", "Bearer " + m_token);
        ack.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
        ack.setTransferTimeout(kStallTimeoutMs);
        QNetworkReply* pAck = m_pNetwork->post(
                ack, QJsonDocument(QJsonObject{{"ids", ids}}).toJson(QJsonDocument::Compact));
        connect(pAck, &QNetworkReply::finished, this, [this, pAck] {
            pAck->deleteLater();
            if (pAck->error() != QNetworkReply::NoError) {
                // they come again next sync and replace the same playlists: harmless
                kLogger.warning() << "playlists/delivered failed:" << pAck->errorString();
            }
            installControllerNext();
        });
    });
}

void BoxSync::installControllerNext() {
    if (!m_installController) {
        if (m_controllerOffer && m_controllerResult.isEmpty()) {
            m_controllerResult = tr("controller v%1 not installed, offered again next sync")
                                         .arg(m_controllerBoxVersion);
        }
        backupDatabase();
        return;
    }
    if (m_controllerIndex >= m_controllerFiles.size()) {
        m_installController = false; // (once)
        QString error;
        const QString dir = userMappingsPath(m_pConfig);
        const QStringList written = boxsync::installControllerFiles(dir,
                m_controllerData,
                m_controllerLocalVersion,
                QDateTime::currentDateTime(),
                &error);
        if (written.isEmpty()) {
            m_controllerResult = tr("controller v%1 NOT installed: %2, offered again next sync")
                                         .arg(m_controllerBoxVersion)
                                         .arg(error);
        } else {
            if (m_controllerReloader) {
                m_controllerReloader(written);
            }
            m_controllerResult = tr("controller v%1 installed and reloaded (your old files: "
                                    "controllers/andy_backup)")
                                         .arg(m_controllerBoxVersion);
            kLogger.info() << "controller v" << m_controllerBoxVersion << "installed:" << written;
        }
        m_controllerData.clear();
        backupDatabase();
        return;
    }
    const SideFile cf = m_controllerFiles.at(m_controllerIndex);
    setState(State::SideFiles, tr("Downloading controller v%1…").arg(m_controllerBoxVersion));
    QNetworkRequest request(QUrl(m_baseUrl + QStringLiteral("/api/controller/") + cf.name));
    request.setRawHeader("Authorization", "Bearer " + m_token);
    request.setTransferTimeout(kStallTimeoutMs);
    QNetworkReply* pReply = m_pNetwork->get(request);
    connect(pReply, &QNetworkReply::finished, this, [this, pReply, cf] {
        pReply->deleteLater();
        const int status = pReply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray data = pReply->readAll();
        const QByteArray gotSha =
                QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex();
        if (pReply->error() != QNetworkReply::NoError || status != 200 || gotSha != cf.sha256) {
            kLogger.warning() << "controller download failed:" << cf.name << status
                              << pReply->errorString();
            // all or nothing: never install half a pair
            m_installController = false;
            m_controllerData.clear();
            m_controllerResult = tr("controller v%1 NOT installed (download failed), offered "
                                    "again next sync")
                                         .arg(m_controllerBoxVersion);
            backupDatabase();
            return;
        }
        m_controllerData.insert(cf.name, data);
        ++m_controllerIndex;
        installControllerNext();
    });
}

// ---------- CP145 Mixxx DB backup (IDEA-23) ----------

void BoxSync::backupDatabase(bool atStart) {
    setState(State::BackingUp,
            atStart ? tr("Backing up the Mixxx database to the box before the sync…")
                    : tr("Backing up the Mixxx database to the box…"));
    // N1: a failed backup at the start stops the sync before anything changed.
    const auto failed = [this, atStart](const QString& message) {
        m_backupFailed = true;
        if (atStart) {
            setState(State::Failed,
                    tr("%1 - sync stopped before anything changed. Ctrl+B to try again.")
                            .arg(message));
            return;
        }
        m_backupResult = message;
        m_extrasDone = true;
        finish();
    };
    const QString snapshot = QDir(m_pConfig->getSettingsPath()).filePath(kDbSnapshotName);
    QFile::remove(snapshot);
    {
        // VACUUM INTO = a consistent copy of the open database (SQLite >= 3.27),
        // made on Mixxx's own connection; a plain file copy could be torn.
        QSqlDatabase database = m_pTrackCollectionManager->internalCollection()->database();
        QSqlQuery query(database);
        QString quoted = snapshot;
        quoted.replace(QChar('\''), QStringLiteral("''"));
        if (!query.exec(QStringLiteral("VACUUM INTO '%1'").arg(quoted))) {
            kLogger.warning() << "VACUUM INTO failed:" << query.lastError().text();
            QFile::remove(snapshot);
            failed(tr("database backup failed (snapshot: %1)").arg(query.lastError().text()));
            return;
        }
    }
    const QByteArray sha = sha256Hex(snapshot);
    auto* pFile = new QFile(snapshot, this);
    if (sha.isEmpty() || !pFile->open(QIODevice::ReadOnly)) {
        delete pFile;
        QFile::remove(snapshot);
        failed(tr("database backup failed (cannot read the snapshot)"));
        return;
    }
    if (atStart) {
        m_startBackupSha = sha;
    } else if (sha == m_startBackupSha) {
        // N1: the sync didn't change the DB - the copy from the start is it.
        delete pFile;
        QFile::remove(snapshot);
        m_extrasDone = true;
        finish();
        return;
    }
    const qint64 size = pFile->size();
    QUrl url(m_baseUrl + QStringLiteral("/api/mixxxdb"));
    url.setQuery(QStringLiteral("size=") + QString::number(size) + QStringLiteral("&sha256=") +
            QString::fromLatin1(sha));
    QNetworkRequest request(url);
    request.setRawHeader("Authorization", "Bearer " + m_token);
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/octet-stream"));
    request.setHeader(QNetworkRequest::ContentLengthHeader, size);
    request.setTransferTimeout(kStallTimeoutMs);
    QNetworkReply* pReply = m_pNetwork->put(request, pFile);
    connect(pReply, &QNetworkReply::uploadProgress, this, [this](qint64 sent, qint64 total) {
        if (m_pDetailLabel && total > 0) {
            m_pDetailLabel->setText(tr("%1 of %2 MB")
                            .arg(sent / 1048576.0, 0, 'f', 1)
                            .arg(total / 1048576.0, 0, 'f', 1));
        }
    });
    connect(pReply, &QNetworkReply::finished, this, [this, pReply, pFile, snapshot, atStart, failed] {
        pReply->deleteLater();
        pFile->close();
        pFile->deleteLater();
        QFile::remove(snapshot);
        const int status = pReply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QJsonObject obj = QJsonDocument::fromJson(pReply->readAll()).object();
        const QString result = obj.value(QStringLiteral("status")).toString();
        QString line;
        if (status == 200 && result == QStringLiteral("stored")) {
            line = atStart ? tr("Mixxx database backed up to the box before the sync")
                           : tr("Mixxx database backed up again after the sync (the sync "
                                "changed it)");
        } else if (status == 200 && result == QStringLiteral("unchanged")) {
            line = atStart ? tr("Mixxx database unchanged since the last backup")
                           : QString();
        } else if (status == 404) {
            // older box server without the archive: say nothing
        } else {
            const QString message = tr("database backup failed (%1)")
                                            .arg(obj.value(QStringLiteral("error"))
                                                            .toString(pReply->errorString()));
            kLogger.warning() << "DB backup upload failed:" << status << message;
            failed(message);
            return;
        }
        if (atStart) {
            m_startBackupResult = line;
            backupSettingsFiles();
            return;
        }
        m_backupResult = line;
        m_extrasDone = true;
        finish();
    });
}

// ---------- rating logs + smart playlists (audit 2026-12-24) ----------

void BoxSync::backupSettingsFiles() {
    const QDir settings(m_pConfig->getSettingsPath());
    QStringList names;
    if (settings.exists(QStringLiteral("andys_smart_playlists.ini"))) {
        names << QStringLiteral("andys_smart_playlists.ini");
    }
    const QString logs = QStringLiteral("live_sessions");
    const auto logFiles = QDir(settings.filePath(logs))
                                  .entryList({QStringLiteral("*.jsonl")}, QDir::Files, QDir::Name);
    for (const QString& log : logFiles) {
        names << logs + QChar('/') + log;
    }
    if (names.isEmpty()) {
        findMovesHere();
        return;
    }
    setState(State::BackingUp, tr("Backing up rating logs and smart playlists to the box…"));
    QNetworkRequest request(QUrl(m_baseUrl + QStringLiteral("/api/settings")));
    request.setRawHeader("Authorization", "Bearer " + m_token);
    request.setTransferTimeout(kStallTimeoutMs);
    QNetworkReply* pReply = m_pNetwork->get(request);
    connect(pReply, &QNetworkReply::finished, this, [this, pReply, settings, names] {
        pReply->deleteLater();
        const int status = pReply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (pReply->error() != QNetworkReply::NoError || status != 200) {
            if (status != 404) { // 404 = older box server: nothing to say
                m_settingsProblem = pReply->errorString();
            }
            findMovesHere();
            return;
        }
        QHash<QString, QByteArray> onBox;
        const auto files = QJsonDocument::fromJson(pReply->readAll())
                                   .object()
                                   .value(QStringLiteral("files"))
                                   .toArray();
        for (const auto& value : files) {
            const QJsonObject f = value.toObject();
            onBox.insert(f.value(QStringLiteral("name")).toString(),
                    f.value(QStringLiteral("sha256")).toString().toLatin1());
        }
        for (const QString& name : names) {
            QFile file(settings.filePath(name));
            if (file.size() > kMaxSettingsFileBytes || !file.open(QIODevice::ReadOnly)) {
                m_settingsProblem = tr("cannot read %1").arg(name);
                continue;
            }
            const QByteArray data = file.readAll();
            if (QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex() !=
                    onBox.value(name)) {
                m_settingsFiles.append(SettingsFile{name, data});
            }
        }
        uploadSettingsFileNext();
    });
}

void BoxSync::uploadSettingsFileNext() {
    if (m_settingsFiles.isEmpty()) {
        findMovesHere();
        return;
    }
    const SettingsFile file = m_settingsFiles.takeFirst();
    QUrl url(m_baseUrl + QStringLiteral("/api/settings"));
    url.setQuery(QStringLiteral("name=") +
                    QString::fromLatin1(QUrl::toPercentEncoding(file.name)) +
                    QStringLiteral("&size=") + QString::number(file.data.size()) +
                    QStringLiteral("&sha256=") +
                    QString::fromLatin1(QCryptographicHash::hash(
                            file.data, QCryptographicHash::Sha256)
                                                .toHex()),
            QUrl::StrictMode);
    QNetworkRequest request(url);
    request.setRawHeader("Authorization", "Bearer " + m_token);
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/octet-stream"));
    request.setTransferTimeout(kStallTimeoutMs);
    QNetworkReply* pReply = m_pNetwork->put(request, file.data);
    connect(pReply, &QNetworkReply::finished, this, [this, pReply, name = file.name] {
        pReply->deleteLater();
        const int status = pReply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (pReply->error() != QNetworkReply::NoError || status != 200) {
            kLogger.warning() << "settings backup failed:" << name << status
                              << pReply->errorString();
            m_settingsProblem = QStringLiteral("%1: %2").arg(name, pReply->errorString());
            if (status == 0) {
                m_settingsFiles.clear(); // no connection: don't wait for each file
            }
        } else {
            ++m_settingsFilesSent;
        }
        uploadSettingsFileNext();
    });
}

void BoxSync::finish() {
    if (!m_extrasDone) {
        // CP145: side files + DB backup run once, after tags/downloads/uploads.
        m_extrasDone = true; // (set first: an error path inside calls finish() again)
        if (m_pullTags) {
            startSideFiles();
        } else {
            startIncoming(); // CP153: "nothing from the box" skips the side files (CP196:
                             // Clawy's playlists still come - he asked for them straight in)
        }
        return;
    }
    // Failed downloads: resume just before the oldest affected song next time,
    // so it gets re-sent (re-applying tags is a no-op).
    qint64 newRev = (m_failedDownloads > 0 || m_declinedDownloads > 0 || m_failedReplaces > 0 ||
                            m_replacesLater > 0 || !m_replacesOnDeck.isEmpty() ||
                            m_movesLater > 0)
            ? std::min(m_minFailedRev - 1, m_serverRev)
            : m_serverRev;
    if (m_pullDeclined) {
        newRev = m_lastRev; // CP153: tags not loaded → the same changes come again
    }
    saveState(std::max(m_lastRev, newRev));
    // CP169 (Andy 2026-12-05, note C2): one line per direction, so "sent" and "loaded"
    // can't be mixed up. CP153 push results first: they are what Andy did.
    QStringList toBox;
    QStringList fromBox;
    QStringList other;
    if (!m_push.confirmed.isEmpty()) {
        toBox << tr("%n tag edit(s) sent and confirmed by the box", "", m_push.confirmed.size());
    }
    if (!m_push.problems.isEmpty()) {
        toBox << tr("%n edit(s) NOT confirmed, kept for the next sync", "", m_push.problems.size());
    }
    if (m_pushNoRelpath > 0) {
        toBox << tr("%n edit(s) not sent: the file is outside library_root", "", m_pushNoRelpath);
    }
    if (m_pullWithoutPush) {
        // CP209: downloaded anyway - say what did NOT go out, and why.
        toBox << tr("%n edit(s) NOT sent (%1), kept for the next sync; those songs were "
                    "not overwritten from the box",
                         "",
                         m_pushUnsent)
                         .arg(m_pushError);
    }
    // CP154: BPM/key ride in the same outbox (counted in the lines above as well).
    if (m_bpmKeyAdjusted > 0 && !m_pullWithoutPush) {
        toBox << tr("%n song(s) with a BPM/key you changed sent along (box: database + MP3)",
                "",
                m_bpmKeyAdjusted);
    }
    if (m_bpmKeyQueued > m_bpmKeyAdjusted && !m_pullWithoutPush) {
        toBox << tr("%n Mixxx analysis value(s) sent along (box: database only, lower confidence)",
                "",
                m_bpmKeyQueued - m_bpmKeyAdjusted);
    }
    if (m_bpmKeyBaselineCreated) {
        toBox << tr("BPM/key: starting point saved, changes from now on go to the box");
    }
    if (!m_bpmKeyProblem.isEmpty()) {
        toBox << tr("BPM/key not sent: %1").arg(m_bpmKeyProblem);
    }
    // CP162 (IDEA-27): approved BPMs (normal colour; unapproved ones are grey).
    if (m_bpmApprovedOwn > 0) {
        fromBox << tr("%n BPM(s) you changed are now approved", "", m_bpmApprovedOwn);
    }
    if (m_bpmApprovedAuto > 0) {
        fromBox << tr("%n BPM(s) approved: they match your BPM on the box", "", m_bpmApprovedAuto);
    }
    if (!m_bpmMismatches.isEmpty()) {
        fromBox << tr("%n song(s) where your box BPM differs from Mixxx's - not approved "
                    "(list below and in track_edits/bpm_mismatches.txt)",
                "",
                static_cast<int>(m_bpmMismatches.size()));
    }
    if (!m_bpmApprovalProblem.isEmpty()) {
        fromBox << tr("BPM approval not compared with the box: %1").arg(m_bpmApprovalProblem);
    }
    // CP181 AUTO MARKERS: faded = unchecked; ✓ in the hotcue menu or T confirms, delete = gone for good.
    // CP182: tempo (⏱) and key (🔑) counted separately (Andy 2026-12-08, key-change markers).
    if (m_autoMarkersPlaced > 0) {
        const int tempo =
                m_autoMarkersPlaced - m_keyMarkersPlaced - m_chorusMarkersPlaced;
        QStringList kinds;
        if (tempo > 0) {
            kinds << tr("%1 tempo-change").arg(tempo);
        }
        if (m_keyMarkersPlaced > 0) {
            kinds << tr("%1 key-change").arg(m_keyMarkersPlaced);
        }
        if (m_chorusMarkersPlaced > 0) {
            kinds << tr("%1 chorus").arg(m_chorusMarkersPlaced);
        }
        fromBox << tr("%1 suggested marker(s) placed on %2 track(s) - faded until "
                      "you confirm them (hotcue menu checkmark), delete the wrong ones")
                           .arg(kinds.join(tr(" and ")))
                           .arg(m_autoMarkerTracks);
    }
    if (m_autoMarkersNoFreePad > 0) {
        fromBox << tr("%n suggested marker(s) not placed: pads 5-16 are all taken", "",
                m_autoMarkersNoFreePad);
    }
    if (m_autoMarkersFallback > 0) {
        fromBox << tr("WARNING: %n suggested marker(s) went to pads 5-8 - pads 9-16 were full", "",
                m_autoMarkersFallback);
    }
    if (m_autoMarkersMoved > 0 || m_autoMarkersNotMoved > 0) {
        fromBox << tr("Once: %1 suggested marker(s) moved from pads 5-8 to pads 9+ "
                      "(stem copies too)%2")
                           .arg(m_autoMarkersMoved)
                           .arg(m_autoMarkersNotMoved > 0
                                           ? tr(", %1 stayed (no free pad 9-16)")
                                                     .arg(m_autoMarkersNotMoved)
                                           : QString());
    }
    if (!m_autoMarkerProblem.isEmpty()) {
        fromBox << tr("Suggested markers not placed: %1").arg(m_autoMarkerProblem);
    }
    // CP156: laptop MP3s (their edits are counted in the lines above as well).
    if (m_laptopQueued > 0) {
        toBox << tr("%n MP3(s) retagged on this computer: their tag changes went along", "",
                m_laptopQueued);
    }
    if (m_laptopRemembered >= 0) {
        toBox << tr("laptop MP3s: %n file(s) remembered, tag changes made on this computer "
                    "from now on go to the box",
                "",
                m_laptopRemembered);
    }
    if (m_laptopUnreadable > 0) {
        toBox << tr("%n MP3(s) on this computer could not be read, tried again next sync", "",
                m_laptopUnreadable);
    }
    if (!m_laptopProblem.isEmpty()) {
        toBox << tr("laptop MP3 changes not sent: %1").arg(m_laptopProblem);
    }
    if (m_pushArchiveFailed) {
        toBox << tr("could not move confirmed edits to the archive - they are re-sent next "
                    "sync (harmless)");
    }
    if (!m_push.warnings.isEmpty()) {
        toBox << tr("%n warning(s) from the box, see below", "", m_push.warnings.size());
    }
    if (m_pullDeclined) {
        fromBox << tr("tags from the box not loaded, offered again next sync");
    } else {
        fromBox << tr("%n track(s) updated", "", m_updatedTracks);
    }
    if (m_downloaded > 0) {
        fromBox << tr("%n song(s) downloaded", "", m_downloaded);
    }
    if (m_skippedExisting > 0) {
        fromBox << tr("%n file(s) already there, left untouched", "", m_skippedExisting);
    }
    if (m_failedDownloads > 0) {
        fromBox << tr("%n download(s) failed, retried next sync", "", m_failedDownloads);
    }
    if (m_declinedDownloads > 0) {
        fromBox << tr("%n new song(s) not downloaded, offered again next sync", "", m_declinedDownloads);
    }
    if (m_ignoredNow > 0) {
        fromBox << tr("%n song(s) never to be imported (menu Box > Ignored songs)", "", m_ignoredNow);
    }
    // CP239: files moved on the box.
    if (m_moved > 0) {
        fromBox << tr("%n file(s) moved like on the box", "", m_moved);
    }
    if (m_movesLater > 0) {
        fromBox << tr("%n file(s) moved on the box, NOT moved here, offered again next sync",
                "",
                m_movesLater);
    }
    if (m_failedMoves > 0) {
        fromBox << tr("%n of them could not be moved, they are where they were", "", m_failedMoves);
    }
    if (!m_movesInUse.isEmpty()) {
        fromBox << tr("in use, so not moved (e.g. on a deck): %1")
                           .arg(m_movesInUse.join(QStringLiteral(", ")));
    }
    if (!m_movesAtBothPlaces.isEmpty()) {
        fromBox << tr("moved on the box, but here at the old AND the new place, left alone: %1")
                           .arg(m_movesAtBothPlaces.join(QStringLiteral(", ")));
    }
    // CP232: songs replaced on the box.
    if (m_replaced > 0) {
        fromBox << tr("%n song(s) replaced with the box version", "", m_replaced);
    }
    if (m_replacesKept > 0) {
        fromBox << tr("%n song(s) keep your version, not asked again", "", m_replacesKept);
    }
    if (m_replacesLater > 0) {
        fromBox << tr("%n replaced song(s) not loaded, offered again next sync", "", m_replacesLater);
    }
    if (m_failedReplaces > 0) {
        fromBox << tr("%n song(s) could NOT be replaced, your file is unchanged, offered again "
                      "next sync",
                "",
                m_failedReplaces);
    }
    if (!m_replacesOnDeck.isEmpty()) {
        fromBox << tr("on a deck, so not replaced (offered again next sync): %1")
                           .arg(m_replacesOnDeck.join(QStringLiteral(", ")));
    }
    if (!m_replacesOtherRate.isEmpty()) {
        fromBox << tr("replaced on the box with another sample rate, NOT offered (cues and beat "
                      "grid would be off): %1")
                           .arg(m_replacesOtherRate.join(QStringLiteral(", ")));
    }
    // CP240: files he moved here.
    if (!m_movedToBox.isEmpty()) {
        toBox << tr("%n file(s) moved on the box like here", "", static_cast<int>(m_movedToBox.size()));
    }
    if (m_placesKept > 0) {
        toBox << tr("%n file(s) you moved stay where they are on the box, not asked again",
                "",
                m_placesKept);
    }
    if (m_placesLater > 0) {
        toBox << tr("%n file(s) you moved NOT moved on the box, asked again next sync",
                "",
                m_placesLater);
    }
    if (!m_failedPlaces.isEmpty()) {
        toBox << tr("could not be moved on the box, asked again next sync: %1")
                         .arg(m_failedPlaces.join(QStringLiteral(", ")));
    }
    if (!m_placesProblem.isEmpty()) {
        toBox << tr("files moved here not compared with the box, tried again next sync (%1)")
                         .arg(m_placesProblem);
    }
    if (m_uploaded > 0) {
        toBox << tr("%n file(s) uploaded to the box", "", m_uploaded);
    }
    if (m_uploadDuplicates > 0) {
        toBox << tr("%n upload(s) skipped: the box has the same audio under another name", "", m_uploadDuplicates);
    }
    if (m_uploadExisting > 0) {
        toBox << tr("%n upload(s) skipped: already on the box", "", m_uploadExisting);
    }
    if (m_failedUploads > 0) {
        toBox << tr("%n upload(s) failed, retried next sync", "", m_failedUploads);
    }
    if (m_declinedUploads > 0) {
        toBox << tr("%n new file(s) not uploaded, offered again next sync", "", m_declinedUploads);
    }
    if (!m_sideFilesUpdated.isEmpty()) {
        fromBox << (m_sideFilesUpdated.contains(kSearchTagsName)
                        ? tr("updated %1 (active now, the tags in the search box after a restart)")
                        : tr("updated %1 (active now)"))
                           .arg(m_sideFilesUpdated.join(QStringLiteral(" + ")));
    }
    if (!m_sideFilesParked.isEmpty()) {
        fromBox << tr("downloaded %1, swapped in at the next Mixxx start")
                         .arg(m_sideFilesParked.join(QStringLiteral(" + ")));
    }
    if (m_failedSideFiles > 0) {
        fromBox << tr("%n side file(s) failed, retried next sync", "", m_failedSideFiles);
    }
    // CP196 (M3): Clawy's playlists + the controller.
    if (!m_incoming.created.isEmpty()) {
        fromBox << tr("new playlist(s) from Clawy: %1").arg(m_incoming.created.join(QStringLiteral(", ")));
    }
    if (!m_incoming.replaced.isEmpty()) {
        fromBox << tr("playlist(s) from Clawy updated: %1")
                           .arg(m_incoming.replaced.join(QStringLiteral(", ")));
    }
    if (!m_incoming.locked.isEmpty()) {
        fromBox << tr("locked, so NOT updated: %1").arg(m_incoming.locked.join(QStringLiteral(", ")));
    }
    if (!m_incoming.waiting.isEmpty()) {
        fromBox << tr("playlist(s) from Clawy that wait for their songs: %1")
                           .arg(m_incoming.waiting.join(QStringLiteral(", ")));
    }
    if (m_incoming.missingTracks > 0) {
        fromBox << tr("%n playlist song(s) not on this computer (left out)",
                "",
                m_incoming.missingTracks);
    }
    if (!m_incomingProblem.isEmpty()) {
        fromBox << tr("playlists from Clawy not loaded: %1").arg(m_incomingProblem);
    }
    if (!m_controllerResult.isEmpty()) {
        fromBox << m_controllerResult;
    }
    if (!m_startBackupResult.isEmpty()) {
        toBox << m_startBackupResult;
    }
    if (!m_backupResult.isEmpty()) {
        toBox << m_backupResult;
    }
    if (m_settingsFilesSent > 0) {
        toBox << tr("%n rating log(s) / smart playlist file backed up", "", m_settingsFilesSent);
    }
    if (!m_settingsProblem.isEmpty()) {
        toBox << tr("rating logs / smart playlists not backed up, retried next sync (%1)")
                         .arg(m_settingsProblem);
    }
    if (metadataExportOn()) {
        other << tr("WARNING: Preferences > Library > \"Synchronize library track metadata "
                    "to and from file tags\" is ON - only the box should write MP3 tags");
    }
    QStringList lines{tr("Synced with the box.")};
    if (!toBox.isEmpty()) {
        lines << tr("This computer → box: %1").arg(toBox.join(QStringLiteral(", ")));
    }
    if (!fromBox.isEmpty()) {
        lines << tr("Box → this computer: %1").arg(fromBox.join(QStringLiteral(", ")));
    }
    lines << other;
    kLogger.info() << "sync done:" << lines.mid(1).join(QStringLiteral(" | "))
                   << "| own edits back from the box, not offered:" << m_echoSongs;
    setState(State::Done, lines.join(QChar('\n')));
    updateSummaryDetail();
    const bool nothingChanged = m_pushQueue.isEmpty() && m_pushNoRelpath == 0 &&
            !m_pullDeclined && !metadataExportOn() && m_updatedTracks == 0 && m_downloaded == 0 &&
            m_failedDownloads == 0 && m_skippedExisting == 0 && m_declinedDownloads == 0 &&
            m_ignoredNow == 0 &&
            m_uploaded == 0 && m_uploadDuplicates == 0 && m_uploadExisting == 0 &&
            m_failedUploads == 0 && m_declinedUploads == 0 && m_sideFilesUpdated.isEmpty() &&
            m_sideFilesParked.isEmpty() && m_failedSideFiles == 0 && !m_backupFailed &&
            m_bpmKeyProblem.isEmpty() && m_laptopProblem.isEmpty() &&
            m_settingsProblem.isEmpty() && m_incoming.waiting.isEmpty() &&
            m_incoming.delivered.isEmpty() && m_incomingProblem.isEmpty() &&
            m_controllerResult.isEmpty() && m_replaced == 0 && m_replacesKept == 0 &&
            m_replacesLater == 0 && m_failedReplaces == 0 && m_replacesOnDeck.isEmpty() &&
            m_replacesOtherRate.isEmpty() && m_moved == 0 && m_movesLater == 0 &&
            m_movesAtBothPlaces.isEmpty() && m_movedToBox.isEmpty() && m_placesKept == 0 &&
            m_placesLater == 0 && m_failedPlaces.isEmpty() && m_placesProblem.isEmpty();
    const bool quiet = m_quiet;
    m_quiet = false;
    if (nothingChanged && quiet) {
        // Andy: after the automatic sync, zero changes → don't show anything.
        if (m_pDialog) {
            m_pDialog->hide();
        }
        return;
    }
    if (quiet && (!m_pDialog || !m_pDialog->isVisible())) {
        showDialog(); // automatic sync with real changes → show the summary
    }
    // CP169 (Andy 2026-12-05, note C1): the summary stays until he clicks OK -
    // no auto-close after a manual sync any more.
}

void BoxSync::setState(State state, const QString& message) {
    m_state = state;
    m_message = message;
    if (state == State::Failed) {
        kLogger.warning() << message;
    }
    updateUi();
    if (state == State::Failed && m_quiet) {
        m_quiet = false;
        showDialog(); // errors always surface, also during the automatic sync
    }
}

void BoxSync::ensureDialog() {
    if (m_pDialog) {
        return;
    }
    auto* pDialog = new QDialog(m_pParentWindow);
    pDialog->setWindowTitle(tr("Box sync"));
    pDialog->setMinimumWidth(440);
    // CP185 (roadmap G1): the summary ("This computer -> box" / "Box -> this computer")
    // is selectable and copyable (mouse, Ctrl+C, right-click Copy) like the list below it.
    constexpr Qt::TextInteractionFlags kSelectable =
            Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard;
    m_pStatusLabel = new QLabel(pDialog);
    m_pStatusLabel->setWordWrap(true);
    m_pStatusLabel->setTextInteractionFlags(kSelectable);
    m_pDetailLabel = new QLabel(pDialog);
    m_pDetailLabel->setTextInteractionFlags(kSelectable);
    m_pProgress = new QProgressBar(pDialog);
    m_pBackgroundButton = new QPushButton(tr("Run in background"), pDialog);
    m_pRetryButton = new QPushButton(tr("Try to connect again"), pDialog);
    m_pDownloadButton = new QPushButton(tr("Download"), pDialog);
    m_pDownloadButton->setDefault(true);
    m_pStopButton = new QPushButton(tr("Stop downloading"), pDialog);
    m_pStopButton->setToolTip(tr("The remaining songs are offered again next sync"));
    m_pStopButton->setVisible(false);
    m_pKeepButton = new QPushButton(tr("Keep mine"), pDialog);
    m_pKeepButton->setVisible(false);
    m_pPullTagsCheck = new QCheckBox(pDialog);
    m_pPullFilesCheck = new QCheckBox(pDialog);
    m_pPullMovesCheck = new QCheckBox(pDialog);
    m_pControllerCheck = new QCheckBox(pDialog);
    m_pSummaryDetailLabel = new QLabel(pDialog);
    m_pSummaryDetailLabel->setWordWrap(true);
    m_pSummaryDetailLabel->setTextInteractionFlags(kSelectable);
    // CP201 (Andy 2026-12-09): which songs are behind the pull question's counts.
    m_pSongsButton = new QPushButton(tr("Show songs"), pDialog);
    m_pSongsList = new QPlainTextEdit(pDialog);
    m_pSongsList->setReadOnly(true);
    m_pSongsList->setLineWrapMode(QPlainTextEdit::NoWrap);
    m_pSongsList->setMinimumHeight(220);
    m_pSongsList->setVisible(false);
    // CP250 (Andy): the new songs with their place in the music folder, "Never import".
    m_pNewSongs = new QWidget(pDialog);
    m_pNewSongsTable = makeSongTable(m_pNewSongs);
    auto* pIgnoreButton = new QPushButton(tr("Never import"), m_pNewSongs);
    pIgnoreButton->setAutoDefault(false);
    pIgnoreButton->setToolTip(
            tr("Puts the selected songs on the ignore list: not loaded, not offered again.\n"
               "They stay on the box. To take one off the list: menu Box > Ignored songs"));
    pIgnoreButton->setEnabled(false);
    auto* pIgnoreAction = new QAction(tr("Never import"), m_pNewSongsTable);
    m_pNewSongsTable->addAction(pIgnoreAction);
    connect(pIgnoreAction, &QAction::triggered, this, &BoxSync::ignoreSelectedSongs);
    connect(pIgnoreButton, &QPushButton::clicked, this, &BoxSync::ignoreSelectedSongs);
    connect(m_pNewSongsTable,
            &QTreeWidget::itemSelectionChanged,
            pIgnoreButton,
            [pIgnoreButton, pTable = m_pNewSongsTable.data()] {
                pIgnoreButton->setEnabled(!pTable->selectedItems().isEmpty());
            });
    auto* pIgnoreRow = new QHBoxLayout;
    pIgnoreRow->addWidget(pIgnoreButton);
    pIgnoreRow->addWidget(new QLabel(
            tr("the selected new songs (Ctrl or Shift + click for several)"), m_pNewSongs));
    pIgnoreRow->addStretch();
    auto* pNewSongsLayout = new QVBoxLayout(m_pNewSongs);
    pNewSongsLayout->setContentsMargins(0, 0, 0, 0);
    pNewSongsLayout->addWidget(m_pNewSongsTable);
    pNewSongsLayout->addLayout(pIgnoreRow);
    m_pNewSongs->setVisible(false);
    connect(m_pSongsButton, &QPushButton::clicked, this, [this]() {
        setSongsShown(!m_pSongsList->isVisible() && !m_pNewSongs->isVisible());
        m_pDialog->adjustSize();
    });
    connect(m_pBackgroundButton, &QPushButton::clicked, this, &BoxSync::onSecondaryButton);
    connect(m_pDownloadButton, &QPushButton::clicked, this, &BoxSync::acceptDownloads);
    connect(m_pRetryButton, &QPushButton::clicked, this, &BoxSync::start);
    connect(m_pStopButton, &QPushButton::clicked, this, &BoxSync::stopDownloads);
    connect(m_pKeepButton, &QPushButton::clicked, this, &BoxSync::keepMine);
    auto* pButtons = new QHBoxLayout;
    pButtons->addStretch();
    pButtons->addWidget(m_pRetryButton);
    pButtons->addWidget(m_pDownloadButton);
    pButtons->addWidget(m_pKeepButton);
    pButtons->addWidget(m_pStopButton);
    pButtons->addWidget(m_pBackgroundButton);
    auto* pLayout = new QVBoxLayout(pDialog);
    pLayout->addWidget(m_pStatusLabel);
    pLayout->addWidget(m_pPullTagsCheck);
    pLayout->addWidget(m_pPullFilesCheck);
    pLayout->addWidget(m_pPullMovesCheck);
    auto* pSongsRow = new QHBoxLayout;
    pSongsRow->addWidget(m_pSongsButton);
    pSongsRow->addStretch();
    pLayout->addLayout(pSongsRow);
    pLayout->addWidget(m_pNewSongs);
    pLayout->addWidget(m_pSongsList);
    pLayout->addWidget(m_pControllerCheck);
    pLayout->addWidget(m_pProgress);
    pLayout->addWidget(m_pDetailLabel);
    pLayout->addWidget(m_pSummaryDetailLabel);
    pLayout->addLayout(pButtons);
    m_pDialog = pDialog;
}

void BoxSync::setSongsShown(bool show) {
    m_pNewSongs->setVisible(
            show && m_state == State::AwaitingPullChoice && !m_downloads.isEmpty());
    m_pSongsList->setVisible(show && !m_pSongsList->document()->isEmpty());
    m_pSongsButton->setText(show ? tr("Hide songs") : tr("Show songs"));
}

void BoxSync::updateNewSongs() {
    qint64 totalBytes = 0;
    m_pNewSongsTable->clear();
    for (const auto& dl : std::as_const(m_downloads)) {
        totalBytes += std::max<qint64>(dl.size, 0);
        addSongRow(m_pNewSongsTable, dl.name, dl.relpath, dl.size);
    }
    m_pPullFilesCheck->setText(tr("New songs on the box: %n file(s), %1 GB", "", m_downloads.size())
                                       .arg(totalBytes / 1073741824.0, 0, 'f', 2));
    m_pPullFilesCheck->setEnabled(!m_downloads.isEmpty());
}

void BoxSync::ignoreSelectedSongs() {
    if (m_state != State::AwaitingPullChoice) {
        return;
    }
    const QStringList selected = selectedRelpaths(m_pNewSongsTable);
    if (selected.isEmpty()) {
        return;
    }
    m_downloads.removeIf([this, &selected](const Download& dl) {
        if (!selected.contains(dl.relpath)) {
            return false;
        }
        m_ignored.add(boxsync::IgnoredFile{dl.relpath, dl.name, dl.size, dl.fileRev});
        ++m_ignoredNow;
        return true;
    });
    kLogger.info() << "never import:" << selected;
    saveState(m_lastRev); // whatever he answers to the question
    updateNewSongs();
    fillIgnoredSongs();
    if (m_pullTagSongs == 0 && m_downloads.isEmpty() && m_moves.isEmpty() &&
            !m_controllerOffer) {
        startReplaceCheck(); // nothing left to ask about
        return;
    }
    m_pNewSongs->setVisible(!m_downloads.isEmpty());
    updateUi();
}

bool BoxSync::isRunning() const {
    return m_state != State::Idle && m_state != State::Done &&
            m_state != State::Unreachable && m_state != State::Failed;
}

void BoxSync::showIgnoredSongs() {
    if (!m_pIgnoredDialog) {
        auto* pDialog = new QDialog(m_pParentWindow);
        pDialog->setWindowTitle(tr("Ignored songs"));
        auto* pLabel = new QLabel(
                tr("Songs on the box that are never loaded to this computer. "
                   "\"Offer again\" takes the selected ones off the list, the next sync asks "
                   "about them."),
                pDialog);
        pLabel->setWordWrap(true);
        m_pIgnoredTable = makeSongTable(pDialog);
        auto* pAgain = new QPushButton(tr("Offer again"), pDialog);
        pAgain->setEnabled(false);
        auto* pClose = new QPushButton(tr("Close list"), pDialog);
        connect(pAgain, &QPushButton::clicked, this, &BoxSync::offerSelectedAgain);
        connect(pClose, &QPushButton::clicked, pDialog, &QDialog::hide);
        connect(m_pIgnoredTable,
                &QTreeWidget::itemSelectionChanged,
                pAgain,
                [pAgain, pTable = m_pIgnoredTable.data()] {
                    pAgain->setEnabled(!pTable->selectedItems().isEmpty());
                });
        auto* pButtons = new QHBoxLayout;
        pButtons->addWidget(pAgain);
        pButtons->addStretch();
        pButtons->addWidget(pClose);
        auto* pLayout = new QVBoxLayout(pDialog);
        pLayout->addWidget(pLabel);
        pLayout->addWidget(m_pIgnoredTable);
        pLayout->addLayout(pButtons);
        m_pIgnoredDialog = pDialog;
    }
    if (!isRunning()) {
        loadState();
    }
    fillIgnoredSongs();
    m_pIgnoredDialog->show();
    m_pIgnoredDialog->raise();
}

void BoxSync::fillIgnoredSongs() {
    if (!m_pIgnoredTable) {
        return;
    }
    m_pIgnoredTable->clear();
    const auto files = m_ignored.files();
    for (const auto& file : files) {
        addSongRow(m_pIgnoredTable, file.name, file.relpath, file.size);
    }
}

void BoxSync::offerSelectedAgain() {
    if (!isRunning()) {
        loadState(); // the end of a sync has saved a newer one
    }
    const QStringList selected = selectedRelpaths(m_pIgnoredTable);
    for (const QString& relpath : selected) {
        m_ignored.offerAgain(relpath);
    }
    kLogger.info() << "offer again:" << selected;
    saveState(m_lastRev);
    fillIgnoredSongs();
}

void BoxSync::showDialog() {
    ensureDialog();
    updateUi();
    m_pDialog->adjustSize(); // the upload question lists file names → grow to fit
    m_pDialog->show();
    m_pDialog->raise();
}

void BoxSync::refreshUnsyncedCount() {
    m_unsyncedCount = static_cast<int>(
            mixxx::trackedits::unsyncedLocations(m_pConfig->getSettingsPath()).size());
    updateUi();
}

bool BoxSync::metadataExportOn() const {
    return metadataExportOnIn(m_pConfig);
}

void BoxSync::updateSummaryDetail() {
    if (!m_pSummaryDetailLabel) {
        ensureDialog();
    }
    // One line per song: "Artist - Title: what the box said" (warnings, then problems).
    auto songName = [this](const QString& id) {
        const QJsonObject entry = m_outboxById.value(id);
        const QString artist = entry.value(QStringLiteral("artist")).toString();
        const QString title = entry.value(QStringLiteral("title")).toString();
        if (artist.isEmpty() && title.isEmpty()) {
            return entry.value(QStringLiteral("relpath")).toString();
        }
        return artist.isEmpty() ? title : artist + QStringLiteral(" - ") + title;
    };
    QStringList lines;
    for (const QJsonObject& wire : std::as_const(m_pushQueue)) {
        const QString id = wire.value(QStringLiteral("id")).toString();
        const auto warnings = m_push.warnings.value(id);
        for (const QString& warning : warnings) {
            lines << QStringLiteral("⚠ ") + songName(id) + QStringLiteral(": ") + warning;
        }
        if (m_push.problems.contains(id)) {
            lines << QStringLiteral("✖ ") + songName(id) + QStringLiteral(": ") +
                            tr("not confirmed (%1)").arg(m_push.problems.value(id));
        }
    }
    for (const QString& mismatch : std::as_const(m_bpmMismatches)) {
        lines << QStringLiteral("≠ BPM ") + mismatch; // CP162
    }
    const int total = static_cast<int>(lines.size());
    if (total > kMaxListedLines) {
        lines = lines.mid(0, kMaxListedLines);
        lines << tr("… and %n more (full answers: track_edits/sent/ and the Mixxx log)",
                "",
                total - kMaxListedLines);
    }
    m_pSummaryDetailLabel->setText(lines.join(QChar('\n')));
    m_pSummaryDetailLabel->setVisible(!lines.isEmpty());
}

void BoxSync::updateUi() {
    const bool busy = m_state == State::Connecting || m_state == State::Pushing ||
            m_state == State::Fetching || m_state == State::Moving ||
            m_state == State::Applying || m_state == State::Downloading ||
            m_state == State::CheckingReplaced || m_state == State::Replacing ||
            m_state == State::CheckingUploads || m_state == State::Uploading ||
            m_state == State::SideFiles || m_state == State::BackingUp;
    const bool askPlaces = m_state == State::AwaitingPlaceChoice;
    const bool askReplace = m_state == State::AwaitingReplaceChoice;
    const bool awaiting = askPlaces || askReplace || m_state == State::AwaitingConsent ||
            m_state == State::AwaitingUploadConsent || m_state == State::AwaitingPullChoice;
    int percent = -1;
    if (m_state == State::Applying && !m_songs.isEmpty()) {
        percent = static_cast<int>(100LL * m_applyIndex / m_songs.size());
    } else if (m_state == State::Moving && !m_moves.isEmpty()) {
        percent = static_cast<int>(100LL * m_moveIndex / m_moves.size());
    } else if (m_state == State::Downloading && !m_downloads.isEmpty()) {
        percent = static_cast<int>(100LL * m_downloadIndex / m_downloads.size());
    } else if (m_state == State::Replacing && !m_replaces.isEmpty()) {
        percent = static_cast<int>(100LL * m_replaceIndex / m_replaces.size());
    } else if (m_state == State::Uploading && !m_uploads.isEmpty()) {
        percent = static_cast<int>(100LL * m_uploadIndex / m_uploads.size());
    }
    if (m_pDialog) {
        m_pStatusLabel->setText(m_message);
        if (busy && percent < 0) {
            m_pProgress->setRange(0, 0); // busy indicator
        } else {
            m_pProgress->setRange(0, 100);
            m_pProgress->setValue(busy ? percent : 100);
        }
        m_pProgress->setVisible(busy || m_state == State::Done);
        if (m_state == State::Applying) {
            m_pDetailLabel->setText(tr("Song %1 of %2").arg(m_applyIndex).arg(m_songs.size()));
        } else if (m_state == State::Moving) {
            m_pDetailLabel->setText(tr("File %1 of %2").arg(m_moveIndex).arg(m_moves.size()));
        } else if (!busy && m_state != State::AwaitingUploadConsent) {
            m_pDetailLabel->clear(); // (upload question: the label lists the files)
        }
        m_pRetryButton->setVisible(m_state == State::Unreachable || m_state == State::Failed);
        m_pStopButton->setVisible(m_state == State::Downloading || m_state == State::Replacing);
        m_pStopButton->setText(m_state == State::Replacing ? tr("Stop replacing")
                                                           : tr("Stop downloading"));
        m_pKeepButton->setVisible(askReplace || askPlaces);
        const bool pushFailed = m_state == State::Failed && m_pushFailed;
        m_pDownloadButton->setVisible(awaiting || pushFailed);
        m_pDownloadButton->setText(pushFailed
                        ? tr("Download anyway")
                        : (m_state == State::AwaitingUploadConsent
                                          ? tr("Upload")
                                          : (m_state == State::AwaitingPullChoice
                                                            ? tr("Load")
                                                            : (askPlaces ? tr("Move on the box")
                                                                         : (askReplace ? tr("Replace")
                                                                                       : tr("Download"))))));
        // CP196: a controller-only question shows just the controller tick box.
        const bool pullRows = m_state == State::AwaitingPullChoice &&
                (m_pullTagSongs > 0 || !m_downloads.isEmpty());
        m_pPullTagsCheck->setVisible(pullRows);
        m_pPullFilesCheck->setVisible(pullRows);
        const bool movesRow = m_state == State::AwaitingPullChoice && !m_moves.isEmpty();
        m_pPullMovesCheck->setVisible(movesRow);
        m_pSongsButton->setVisible(pullRows || movesRow || askReplace || askPlaces);
        if (!pullRows && !movesRow && !askReplace && !askPlaces) {
            m_pSongsList->setVisible(false);
        }
        if (m_state != State::AwaitingPullChoice) {
            m_pNewSongs->setVisible(false);
        }
        m_pControllerCheck->setVisible(m_state == State::AwaitingPullChoice && m_controllerOffer);
        if (m_state != State::Done && m_state != State::Failed) {
            m_pSummaryDetailLabel->setVisible(false);
        }
        m_pBackgroundButton->setText(awaiting
                        ? tr("Not now")
                        : (busy ? tr("Run in background")
                                : (m_state == State::Done ? tr("OK") : tr("Close"))));
    }
    if (m_pMenu) {
        QString title;
        switch (m_state) {
        case State::Idle:
            title = tr("Box");
            break;
        case State::Pushing:
            title = tr("Box: sending edits…");
            break;
        case State::AwaitingPlaceChoice:
            title = tr("Box: move %n file(s) there too?", "", static_cast<int>(m_placesHere.size()));
            break;
        case State::AwaitingPullChoice:
            title = tr("Box: load changes?");
            break;
        case State::Connecting:
        case State::Fetching:
            title = tr("Box: connecting…");
            break;
        case State::CheckingReplaced:
            title = tr("Box: comparing songs…");
            break;
        case State::AwaitingReplaceChoice:
            title = tr("Box: replace %n song(s)?", "", m_replaces.size());
            break;
        case State::CheckingUploads:
            title = tr("Box: checking for new files…");
            break;
        case State::SideFiles:
            title = tr("Box: updating side files…");
            break;
        case State::BackingUp:
            title = tr("Box: backing up the database…");
            break;
        case State::Moving:
        case State::Applying:
        case State::Downloading:
        case State::Replacing:
        case State::Uploading:
            title = tr("Box: syncing %1%").arg(std::max(percent, 0));
            break;
        case State::AwaitingConsent:
            title = tr("Box: %n new song(s)", "", m_downloads.size());
            break;
        case State::AwaitingUploadConsent:
            title = tr("Box: %n file(s) to upload", "", m_uploads.size());
            break;
        case State::Done:
            title = tr("Box: synced");
            break;
        case State::Unreachable:
            title = tr("Box: not reachable");
            break;
        case State::Failed:
            title = tr("Box: sync failed");
            break;
        }
        // CP153 (Andy): the unsynced count always visible.
        if (m_unsyncedCount > 0 &&
                (m_state == State::Idle || m_state == State::Done ||
                        m_state == State::Unreachable || m_state == State::Failed)) {
            title += tr(" (%n unsynced)", "", m_unsyncedCount);
        }
        m_pMenu->setTitle(title);
    }
}

void BoxSync::attachToMenuBar(QMenuBar* pMenuBar) {
    if (!pMenuBar || pMenuBar == m_pMenuBar) {
        return;
    }
    m_pMenuBar = pMenuBar;
    m_pMenu = new QMenu(tr("Box"), pMenuBar);
    QAction* pShow = m_pMenu->addAction(tr("Show sync progress"));
    connect(pShow, &QAction::triggered, this, &BoxSync::showDialog);
    QAction* pSync = m_pMenu->addAction(tr("Sync with box now"));
    // CP143: the only way to sync (no automatic startup sync).
    pSync->setShortcut(QKeySequence(tr("Ctrl+B")));
    pSync->setShortcutContext(Qt::ApplicationShortcut);
    connect(pSync, &QAction::triggered, this, &BoxSync::start);
    QAction* pIgnored = m_pMenu->addAction(tr("Ignored songs…"));
    connect(pIgnored, &QAction::triggered, this, &BoxSync::showIgnoredSongs);
    pMenuBar->addMenu(m_pMenu);
    refreshUnsyncedCount(); // calls updateUi()
}
