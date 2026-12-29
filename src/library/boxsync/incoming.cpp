#include "library/boxsync/incoming.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSqlError>
#include <QSqlQuery>

#include "library/boxsync/boxsync.h"
#include "library/boxsync/moved.h"
#include "library/dao/playlistdao.h"
#include "library/drivestems.h"
#include "library/trackcollection.h"
#include "library/trackcollectionmanager.h"
#include "track/track.h"
#include "util/logger.h"

namespace {

const mixxx::Logger kLogger("BoxSyncIncoming");

const QString kFolder = QStringLiteral("Incoming");
const QString kLobster = QStringLiteral("🦞");

bool ensureTable(const QSqlDatabase& db, QString* pError) {
    QSqlQuery query(db);
    // INTEGER PRIMARY KEY = the rowid, no sqlite_autoindex_* without the andy_ prefix.
    if (!query.exec(QStringLiteral(
                "CREATE TABLE IF NOT EXISTS andy_incoming_playlists ("
                "playlist_id INTEGER PRIMARY KEY, "
                "box_name TEXT NOT NULL, "
                "updated_at TEXT NOT NULL)"))) {
        *pError = query.lastError().text();
        return false;
    }
    return true;
}

/// Our playlist for that box name, or -1.
int ownPlaylistId(const QSqlDatabase& db, const QString& boxName) {
    QSqlQuery query(db);
    query.prepare(QStringLiteral(
            "SELECT playlist_id FROM andy_incoming_playlists WHERE box_name = :name "
            "ORDER BY updated_at DESC"));
    query.bindValue(QStringLiteral(":name"), boxName);
    if (!query.exec() || !query.next()) {
        return -1;
    }
    return query.value(0).toInt();
}

void rememberOwnPlaylist(const QSqlDatabase& db, const QString& boxName, int playlistId) {
    QSqlQuery query(db);
    query.prepare(QStringLiteral("DELETE FROM andy_incoming_playlists WHERE box_name = :name "
                                 "OR playlist_id = :id"));
    query.bindValue(QStringLiteral(":name"), boxName);
    query.bindValue(QStringLiteral(":id"), playlistId);
    query.exec();
    query.prepare(QStringLiteral(
            "INSERT INTO andy_incoming_playlists (playlist_id, box_name, updated_at) "
            "VALUES (:id, :name, :time)"));
    query.bindValue(QStringLiteral(":id"), playlistId);
    query.bindValue(QStringLiteral(":name"), boxName);
    query.bindValue(QStringLiteral(":time"),
            QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
    if (!query.exec()) {
        kLogger.warning() << "could not remember incoming playlist" << boxName << ":"
                          << query.lastError().text();
    }
}

QString cleanBoxName(QString name) {
    name = name.trimmed();
    if (name.startsWith(kLobster)) {
        name = name.mid(kLobster.size()).trimmed();
    }
    name.replace(QChar('/'), QChar('-'));
    name.replace(QChar('\\'), QChar('-'));
    return name.simplified().left(120);
}

} // namespace

QList<boxsync::IncomingPlaylist> boxsync::parseIncomingPlaylists(const QJsonObject& answer) {
    QList<IncomingPlaylist> out;
    const auto playlistValues = answer.value(QStringLiteral("playlists")).toArray();
    for (const auto& value : playlistValues) {
        const QJsonObject obj = value.toObject();
        IncomingPlaylist playlist;
        playlist.id = obj.value(QStringLiteral("id")).toInteger();
        playlist.name = cleanBoxName(obj.value(QStringLiteral("name")).toString());
        const auto trackValues = obj.value(QStringLiteral("tracks")).toArray();
        for (const auto& relpath : trackValues) {
            playlist.relpaths << relpath.toString();
        }
        playlist.rev = obj.value(QStringLiteral("rev")).toInteger();
        if (playlist.id > 0 && !playlist.name.isEmpty()) {
            out << playlist;
        }
    }
    return out;
}

QString boxsync::incomingPlaylistName(const QString& boxName) {
    return kFolder + QChar('/') + kLobster + QChar(' ') + cleanBoxName(boxName);
}

boxsync::IncomingImport boxsync::importIncomingPlaylists(
        TrackCollectionManager* pTrackCollectionManager,
        const QString& libraryRoot,
        const QList<IncomingPlaylist>& playlists,
        const QSet<QString>& notLoadedPaths,
        qint64 syncedRev,
        const QHash<QString, QString>& oldPlaces) {
    IncomingImport result;
    if (playlists.isEmpty()) {
        return result;
    }
    TrackCollection* pCollection = pTrackCollectionManager->internalCollection();
    const QSqlDatabase db = pCollection->database();
    if (!ensureTable(db, &result.problem)) {
        kLogger.warning() << "andy_incoming_playlists:" << result.problem;
        return result;
    }
    PlaylistDAO& dao = pCollection->getPlaylistDAO();
    const auto driveStems = mixxx::drivestems::stemsOnlyOnDrive(db); // CP237
    QList<int> positions;
    for (const IncomingPlaylist& incoming : playlists) {
        const int ownId = ownPlaylistId(db, incoming.name);
        const bool ownExists = ownId >= 0 && dao.playlistExists(ownId) &&
                dao.getHiddenType(ownId) == PlaylistDAO::PLHT_NOT_HIDDEN;
        if (ownExists && dao.isPlaylistLocked(ownId)) {
            result.locked << dao.getPlaylistName(ownId);
            result.delivered << incoming.id;
            continue;
        }
        QList<TrackId> trackIds;
        int missing = 0;
        bool songsStillComing = false;
        for (const QString& relpath : incoming.relpaths) {
            const QString boxPath = localPathInside(libraryRoot, relpath);
            const QString path =
                    oldPlaces.value(mixxx::drivestems::pathKey(boxPath), boxPath);
            const TrackId onDrive = driveStems.value(mixxx::drivestems::pathKey(path));
            if (onDrive.isValid()) {
                trackIds << onDrive;
                continue;
            }
            if (path.isEmpty() || !QFileInfo::exists(path)) {
                ++missing;
                songsStillComing = songsStillComing || incoming.rev > syncedRev ||
                        notLoadedPaths.contains(path);
                continue;
            }
            const TrackPointer pTrack = getOrAddTrackOf(pTrackCollectionManager, path);
            if (!pTrack || !pTrack->getId().isValid()) {
                ++missing;
                continue;
            }
            trackIds << pTrack->getId();
        }
        if (songsStillComing || (missing > 0 && trackIds.isEmpty())) {
            result.waiting << QObject::tr("%1 (%2 of %3 songs missing)")
                                      .arg(incoming.name)
                                      .arg(missing)
                                      .arg(incoming.relpaths.size());
            continue; // not delivered: comes again next sync
        }
        result.missingTracks += missing;
        if (ownExists) {
            const QString shownName = dao.getPlaylistName(ownId);
            // Same playlist, contents swapped (it may have been renamed or moved since).
            positions.clear();
            const int count = dao.tracksInPlaylist(ownId);
            for (int position = 1; position <= count; ++position) {
                positions << position;
            }
            if (!positions.isEmpty()) {
                dao.removeTracksFromPlaylist(ownId, positions);
            }
            if (!trackIds.isEmpty() && !dao.appendTracksToPlaylist(trackIds, ownId)) {
                kLogger.warning() << "could not fill incoming playlist" << shownName;
                continue; // not delivered: tried again next sync
            }
            rememberOwnPlaylist(db, incoming.name, ownId);
            result.replaced << shownName;
            result.delivered << incoming.id;
            continue;
        }
        QString name = incomingPlaylistName(incoming.name);
        // Taken by one of his own playlists → "… (2)"; his is never touched.
        const int newId = dao.createUniquePlaylist(&name);
        if (newId < 0) {
            kLogger.warning() << "could not create incoming playlist" << name;
            continue;
        }
        if (!trackIds.isEmpty() && !dao.appendTracksToPlaylist(trackIds, newId)) {
            kLogger.warning() << "could not fill incoming playlist" << name;
        }
        rememberOwnPlaylist(db, incoming.name, newId);
        result.created << name;
        result.delivered << incoming.id;
    }
    kLogger.info() << "incoming playlists: created" << result.created << "replaced"
                   << result.replaced << "locked" << result.locked << "waiting"
                   << result.waiting << "missing tracks"
                   << result.missingTracks;
    return result;
}

int boxsync::controllerVersionOf(const QByteArray& script) {
    static const QRegularExpression kVersion(QStringLiteral("using version v(\\d+)"));
    int best = -1;
    auto it = kVersion.globalMatch(QString::fromUtf8(script));
    while (it.hasNext()) {
        best = std::max(best, it.next().captured(1).toInt());
    }
    return best;
}

bool boxsync::isSafeControllerFileName(const QString& name) {
    static const QRegularExpression kName(
            QStringLiteral("^[A-Za-z0-9_.-]+\\.(midi\\.xml|js)$"));
    return !name.startsWith(QChar('.')) && kName.match(name).hasMatch();
}

QStringList boxsync::installControllerFiles(const QString& mappingsDir,
        const QHash<QString, QByteArray>& files,
        int oldVersion,
        const QDateTime& time,
        QString* pError) {
    QDir dir(mappingsDir);
    const QDir backupDir(dir.filePath(QStringLiteral("andy_backup")));
    if (!QDir().mkpath(dir.absolutePath()) || !QDir().mkpath(backupDir.absolutePath())) {
        *pError = QObject::tr("cannot create %1").arg(backupDir.absolutePath());
        return {};
    }
    QStringList names = files.keys();
    for (const QString& name : std::as_const(names)) {
        if (!isSafeControllerFileName(name)) {
            *pError = QObject::tr("refused file name %1").arg(name);
            return {};
        }
    }
    // XML first, script last: the script watcher reloads it the moment it changes.
    std::sort(names.begin(), names.end(), [](const QString& a, const QString& b) {
        const bool aJs = a.endsWith(QStringLiteral(".js"));
        const bool bJs = b.endsWith(QStringLiteral(".js"));
        return aJs != bJs ? bJs : a < b;
    });
    const QString stamp = QStringLiteral("v%1-%2").arg(
            oldVersion >= 0 ? QString::number(oldVersion) : QStringLiteral("unknown"),
            time.toString(QStringLiteral("yyyyMMdd-HHmmss")));
    for (const QString& name : std::as_const(names)) {
        const QString target = dir.filePath(name);
        if (!QFile::exists(target)) {
            continue;
        }
        const QString backup = backupDir.filePath(name + QChar('.') + stamp + ".bak");
        QFile::remove(backup);
        if (!QFile::copy(target, backup)) {
            *pError = QObject::tr("could not back up %1").arg(name);
            return {};
        }
    }
    QStringList written;
    for (const QString& name : std::as_const(names)) {
        const QString target = dir.filePath(name);
        QSaveFile file(target);
        const QByteArray& data = files.value(name);
        if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() ||
                !file.commit()) {
            *pError = QObject::tr("could not write %1").arg(target);
            return {};
        }
        written << QFileInfo(target).absoluteFilePath();
    }
    return written;
}
