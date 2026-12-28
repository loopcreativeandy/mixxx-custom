#include "library/boxsync/moved.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QSqlError>
#include <QSqlQuery>
#include <optional>

#include "library/boxsync/boxsync.h"
#include "library/boxsync/replaced.h"
#include "library/drivestems.h"
#include "library/externaldrive.h"
#include "library/trackedits/tagedit.h"
#include "util/db/sqltransaction.h"
#include "util/logger.h"

namespace boxsync {

namespace {

const mixxx::Logger kLogger("BoxSyncMoved");

struct LocationRow {
    int id = -1;
    QString location;
    TrackId trackId; // invalid = a leftover without a track
};

/// The row of a path, the way Mixxx spelled it.
std::optional<LocationRow> rowAt(const QSqlDatabase& db, const QString& path) {
    QString sql = QStringLiteral(
            "SELECT track_locations.id, track_locations.location, library.id "
            "FROM track_locations "
            "LEFT JOIN library ON library.location = track_locations.id "
            "WHERE track_locations.location = ?");
    if (mixxx::externaldrive::kPathCase == Qt::CaseInsensitive) {
        sql += QStringLiteral(" COLLATE NOCASE");
    }
    QSqlQuery query(db);
    query.prepare(sql);
    query.addBindValue(path);
    if (!query.exec()) {
        kLogger.warning() << "looking up" << path << "failed:" << query.lastError().text();
        return std::nullopt;
    }
    if (!query.next()) {
        return std::nullopt;
    }
    return LocationRow{query.value(0).toInt(),
            query.value(1).toString(),
            query.value(2).isNull() ? TrackId() : TrackId(query.value(2))};
}

bool setLocation(const QSqlDatabase& db, int rowId, const QString& location, bool isMissing) {
    const auto slash = location.lastIndexOf(QChar('/'));
    QSqlQuery query(db);
    query.prepare(QStringLiteral(
            "UPDATE track_locations SET location = ?, directory = ?, filename = ?, "
            "fs_deleted = ?, needs_verification = 0 WHERE id = ?"));
    query.addBindValue(location);
    query.addBindValue(location.left(slash));
    query.addBindValue(location.mid(slash + 1));
    query.addBindValue(isMissing ? 1 : 0);
    query.addBindValue(rowId);
    if (!query.exec()) {
        kLogger.warning() << "changing a path failed:" << query.lastError().text();
        return false;
    }
    return true;
}

/// Only values of track_locations change. No track is made or deleted.
bool moveTrack(const QSqlDatabase& db, const LocationRow& row, const QString& newLocation) {
    SqlTransaction transaction(db); // rolls back unless committed
    const auto other = rowAt(db, newLocation);
    if (other && other->id != row.id) {
        if (other->trackId.isValid()) {
            // There was no file, so this is a lost or hidden track. It takes the old path,
            // where there is no file either, and keeps its cues and play history.
            return setLocation(db, other->id, newLocation + QStringLiteral(".moving"), true) &&
                    setLocation(db, row.id, newLocation, false) &&
                    setLocation(db, other->id, row.location, true) &&
                    transaction.commit();
        }
        QSqlQuery query(db); // a leftover, the path is unique
        query.prepare(QStringLiteral("DELETE FROM track_locations WHERE id = ?"));
        query.addBindValue(other->id);
        if (!query.exec()) {
            kLogger.warning() << "clearing the path failed:" << query.lastError().text();
            return false;
        }
    }
    return setLocation(db, row.id, newLocation, false) && transaction.commit();
}

bool isFile(const QString& path) {
    const QFileInfo info(path);
    return info.isFile() && !info.isSymLink();
}

QString songName(const QJsonObject& song, const QString& path) {
    const QString artist = song.value(QStringLiteral("artist")).toString().trimmed();
    const QString title = song.value(QStringLiteral("title")).toString().trimmed();
    if (title.isEmpty()) {
        return QFileInfo(path).fileName();
    }
    return artist.isEmpty() ? title : artist + QStringLiteral(" - ") + title;
}

} // namespace

TrackId trackAt(const QSqlDatabase& db, const QString& path) {
    const auto row = rowAt(db, path);
    return row ? row->trackId : TrackId();
}

QList<MovedFile> movedCandidates(const QSqlDatabase& db,
        const QList<QJsonObject>& songs,
        const QString& libraryRoot,
        QStringList* pAtBothPlaces) {
    QList<MovedFile> out;
    for (const QJsonObject& song : songs) {
        const auto files = song.value(QStringLiteral("files")).toArray();
        for (const auto& value : files) {
            const QJsonObject file = value.toObject();
            const auto oldRelpaths = file.value(QStringLiteral("old_paths")).toArray();
            if (oldRelpaths.isEmpty() || file.value(QStringLiteral("missing")).toInt() != 0) {
                continue;
            }
            MovedFile moved;
            moved.newRelpath = file.value(QStringLiteral("relpath")).toString();
            moved.newPath = localPathInside(libraryRoot, moved.newRelpath);
            if (moved.newPath.isEmpty()) {
                continue;
            }
            const bool isThere = QFileInfo::exists(moved.newPath);
            for (auto i = oldRelpaths.size() - 1; i >= 0; --i) { // the latest one first
                const QString oldRelpath = oldRelpaths.at(i).toString();
                const QString oldPath = localPathInside(libraryRoot, oldRelpath);
                if (oldPath.isEmpty() ||
                        mixxx::drivestems::pathKey(oldPath) ==
                                mixxx::drivestems::pathKey(moved.newPath)) {
                    continue;
                }
                if (isFile(oldPath)) {
                    if (isThere) {
                        pAtBothPlaces->append(songName(song, moved.newPath));
                        break;
                    }
                } else if (!isThere || !trackAt(db, oldPath).isValid() ||
                        trackAt(db, moved.newPath).isValid()) {
                    continue;
                }
                moved.oldRelpath = oldRelpath;
                moved.oldPath = oldPath;
                moved.trackOnly = isThere;
                break;
            }
            if (moved.oldPath.isEmpty()) {
                continue;
            }
            moved.name = songName(song, moved.newPath);
            moved.size = file.value(QStringLiteral("size")).toInteger();
            moved.rev = file.value(QStringLiteral("rev"))
                                .toInteger(song.value(QStringLiteral("rev")).toInteger());
            moved.hashes.append(file.value(QStringLiteral("audio_hash")).toString().toLatin1());
            const auto oldHashes = file.value(QStringLiteral("old_hashes")).toArray();
            for (const auto& hash : oldHashes) {
                moved.hashes.append(hash.toString().toLatin1());
            }
            out.append(moved);
        }
    }
    return out;
}

QList<MovedFile> sameFileHere(const QList<MovedFile>& candidates) {
    QList<MovedFile> out;
    for (const MovedFile& file : candidates) {
        const QString path = file.trackOnly ? file.newPath : file.oldPath;
        if (QFileInfo(path).size() != file.size) {
            const QByteArray here = audioHash(path);
            if (here.isEmpty() || !file.hashes.contains(here)) {
                kLogger.info() << "moved on the box, but the file here is another one, left alone:"
                               << path;
                continue;
            }
        }
        out.append(file);
    }
    return out;
}

MoveResult moveFile(const QSqlDatabase& db, const MovedFile& file) {
    MoveResult result;
    const auto row = rowAt(db, file.oldPath);
    if (!file.trackOnly) {
        if (QFileInfo::exists(file.newPath)) {
            result.problem = QObject::tr("there is a file already");
            return result;
        }
        if (!QDir().mkpath(QFileInfo(file.newPath).absolutePath()) ||
                !QFile::rename(file.oldPath, file.newPath)) {
            result.problem = QObject::tr("the file is in use");
            return result;
        }
    }
    if (row && row->trackId.isValid()) {
        // The music folder the way Mixxx spelled it for this track.
        const QString newLocation =
                row->location.endsWith(QChar('/') + file.oldRelpath, Qt::CaseInsensitive)
                ? row->location.chopped(file.oldRelpath.size()) + file.newRelpath
                : file.newPath;
        if (!moveTrack(db, *row, newLocation)) {
            result.problem = QObject::tr("the library could not be changed");
            if (!file.trackOnly && !QFile::rename(file.newPath, file.oldPath)) {
                kLogger.warning() << "the file stays at" << file.newPath;
            }
            return result;
        }
        result.trackId = row->trackId;
        result.oldLocation = row->location;
        result.newLocation = newLocation;
    }
    result.moved = true;
    return result;
}

bool moveRememberedPaths(const QString& settingsPath,
        const QList<MovedFile>& files,
        const QList<MoveResult>& results) {
    BpmKeyMap baseline;
    LaptopFileMap laptopFiles;
    const bool hasBaseline = readBpmKeyBaseline(settingsPath, &baseline);
    const bool hasLaptopFiles = readLaptopFiles(settingsPath, &laptopFiles);
    bool baselineChanged = false;
    bool laptopFilesChanged = false;
    QHash<QString, mixxx::trackedits::NewPlace> newPlaces;
    for (int i = 0; i < files.size() && i < results.size(); ++i) {
        const MovedFile& file = files.at(i);
        const MoveResult& result = results.at(i);
        if (!result.moved) {
            continue;
        }
        const QString newLocation =
                result.newLocation.isEmpty() ? file.newPath : result.newLocation;
        newPlaces.insert(mixxx::drivestems::pathKey(file.oldPath), {newLocation, file.newRelpath});
        if (const auto it = baseline.constFind(result.oldLocation); it != baseline.constEnd()) {
            const BpmKey value = it.value();
            baseline.erase(it);
            baseline.insert(newLocation, value);
            baselineChanged = true;
        }
        if (const auto it = laptopFiles.constFind(file.oldRelpath);
                it != laptopFiles.constEnd()) {
            const LaptopFile value = it.value();
            laptopFiles.erase(it);
            laptopFiles.insert(file.newRelpath, value);
            laptopFilesChanged = true;
        }
    }
    bool ok = mixxx::trackedits::moveOutboxPaths(settingsPath, newPlaces);
    if (hasBaseline && baselineChanged) {
        ok = writeBpmKeyBaseline(settingsPath, baseline) && ok;
    }
    if (hasLaptopFiles && laptopFilesChanged) {
        ok = writeLaptopFiles(settingsPath, laptopFiles) && ok;
    }
    return ok;
}

} // namespace boxsync
