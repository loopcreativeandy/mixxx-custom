#include "library/drivestems.h"

#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QSqlError>
#include <QSqlQuery>
#include <QVariant>
#include <algorithm>
#include <utility>

#include "library/externaldrive.h"
#include "library/stemoriginal.h"
#include "track/bargrid.h"
#include "track/trackref.h"
#include "util/db/sqltransaction.h"
#include "util/logger.h"

namespace mixxx::drivestems {

namespace {

const Logger kLogger("DriveStems");

using externaldrive::isSameOrInside;
using externaldrive::withSlash;

/// Column `state` of our table.
enum class State {
    /// The drive is in use and has the file.
    Here = 0,
    /// Hidden: the drive isn't in use.
    Away = 1,
    /// The drive is in use, but the file is neither there nor on the laptop.
    /// Shows up under Missing Tracks like any other lost file.
    Gone = 2,
};

struct Row {
    QVariant locationId;
    TrackId trackId;
    QString location;
    qint64 fileSize = 0;
    bool isMissing = false;
    /// Set if the track is in our table.
    QString localPath;
    State state = State::Here;
    bool isRemoved = false;
};

bool isFile(const QString& path) {
    return QFileInfo(path).isFile();
}

QString fileNameOf(const QString& path) {
    return path.mid(path.lastIndexOf(QChar('/')) + 1);
}

QString directoryOf(const QString& path) {
    return path.left(path.lastIndexOf(QChar('/')));
}

bool execBound(QSqlQuery* pQuery, const char* what) {
    if (pQuery->exec()) {
        return true;
    }
    kLogger.warning() << what << "failed:" << pQuery->lastError().text();
    return false;
}

class Resolver {
  public:
    Resolver(const QSqlDatabase& database, const Drive& drive, const QSet<TrackId>& tracksInUse)
            : m_database(database),
              m_drive(drive),
              m_tracksInUse(tracksInUse) {
    }

    bool run(Changes* pChanges) {
        m_pChanges = pChanges;
        if (!loadRows()) {
            return false;
        }
        adoptRowsWithADrivePath();

        QList<int> lostRows;
        for (int i = 0; i < m_rows.size() && m_ok; ++i) {
            if (m_rows[i].isRemoved) {
                continue;
            }
            const bool wasOnDrive = !m_rows[i].localPath.isEmpty();
            const QString localPath = wasOnDrive ? m_rows[i].localPath : m_rows[i].location;
            const auto itStem = m_drive.stems.constFind(pathKey(localPath));
            const bool isOnDrive = itStem != m_drive.stems.constEnd();
            if (!wasOnDrive && !isOnDrive) {
                continue; // not our business
            }
            if (isFile(localPath)) {
                if (wasOnDrive) {
                    moveTo(i, localPath, QString());
                }
            } else if (isOnDrive) {
                moveTo(i, itStem->drivePath, itStem->localPath);
            } else {
                lostRows.append(i);
            }
        }
        collectNewStems();
        for (int i : std::as_const(lostRows)) {
            if (m_ok && !m_rows[i].isRemoved && !followMoveOnDrive(i)) {
                hide(i, isCovered(m_rows[i].localPath) ? State::Gone : State::Away);
            }
        }
        return m_ok;
    }

  private:
    bool loadRows() {
        QSqlQuery query(m_database);
        query.setForwardOnly(true);
        if (!query.exec(QStringLiteral(
                    "SELECT track_locations.id, library.id, track_locations.location, "
                    "track_locations.filesize, track_locations.fs_deleted, "
                    "andy_drive_stem.local_location, andy_drive_stem.state "
                    "FROM track_locations "
                    "JOIN library ON library.location = track_locations.id "
                    "LEFT JOIN andy_drive_stem "
                    "ON andy_drive_stem.location_id = track_locations.id "
                    "WHERE andy_drive_stem.location_id IS NOT NULL "
                    "OR track_locations.filename LIKE '%.stem.%' "
                    "ORDER BY library.id"))) {
            kLogger.warning() << "could not read the stems:" << query.lastError().text();
            return false;
        }
        while (query.next()) {
            Row row;
            row.locationId = query.value(0);
            row.trackId = TrackId(query.value(1));
            row.location = query.value(2).toString();
            row.fileSize = query.value(3).toLongLong();
            row.isMissing = query.value(4).toInt() != 0;
            row.localPath = query.value(5).toString();
            row.state = static_cast<State>(query.value(6).toInt());
            m_rowByLocation.insert(pathKey(row.location), static_cast<int>(m_rows.size()));
            m_rows.append(row);
        }
        return true;
    }

    /// Added from the drive by hand (dragged from the file browser) before.
    void adoptRowsWithADrivePath() {
        for (const Stem& stem : m_drive.stems) {
            const int i = m_rowByLocation.value(pathKey(stem.drivePath), -1);
            if (i >= 0 && m_rows[i].localPath.isEmpty()) {
                remember(&m_rows[i], stem.localPath, State::Here);
            }
        }
    }

    void collectNewStems() {
        QSet<QString> known;
        for (const Row& row : std::as_const(m_rows)) {
            if (!row.isRemoved) {
                known.insert(pathKey(row.localPath.isEmpty() ? row.location : row.localPath));
            }
        }
        for (auto it = m_drive.stems.constBegin(); it != m_drive.stems.constEnd(); ++it) {
            // On the laptop as well = the normal library scan adds that one.
            if (!known.contains(it.key()) && !isFile(it->localPath)) {
                m_pChanges->newStems.append(*it);
            }
        }
        std::sort(m_pChanges->newStems.begin(),
                m_pChanges->newStems.end(),
                [](const Stem& a, const Stem& b) { return a.drivePath < b.drivePath; });
    }

    /// The same file in another folder of the drive: he tidied up there.
    bool followMoveOnDrive(int i) {
        const Row& row = m_rows[i];
        const QString name = fileNameOf(row.location);
        int match = -1;
        for (int n = 0; n < m_pChanges->newStems.size(); ++n) {
            const QString& path = m_pChanges->newStems[n].drivePath;
            if (fileNameOf(path) == name && QFileInfo(path).size() == row.fileSize) {
                if (match >= 0) {
                    return false; // two of them, don't guess
                }
                match = n;
            }
        }
        if (match < 0) {
            return false;
        }
        const Stem stem = m_pChanges->newStems.takeAt(match);
        moveTo(i, stem.drivePath, stem.localPath);
        return true;
    }

    /// The folder it belongs to is on the drive that is in use now.
    bool isCovered(const QString& localPath) const {
        return m_drive.isThere &&
                std::any_of(m_drive.folders.constBegin(),
                        m_drive.folders.constEnd(),
                        [&localPath](const FolderPair& pair) {
                            return isSameOrInside(localPath, pair.localDir);
                        });
    }

    /// localPath empty = `target` is on the laptop.
    void moveTo(int i, const QString& target, const QString& localPath) {
        const int other = m_rowByLocation.value(pathKey(target), -1);
        if (other >= 0 && other != i) {
            // Two tracks for one file. Sorted by id: the smaller index is the older one.
            const int older = std::min(i, other);
            const int newer = std::max(i, other);
            const int spare = isUntouched(newer) ? newer : isUntouched(older) ? older : -1;
            if (spare < 0) {
                // Andy worked on both. The one that has the file stays visible.
                hide(i, State::Away);
                return;
            }
            const TrackId spareId = m_rows[spare].trackId;
            remove(spare);
            if (spare == i) {
                m_pChanges->relocated.append(RelocatedTrack(
                        TrackRef::fromFilePath(m_rows[i].location, m_rows[other].trackId),
                        TrackRef::fromFilePath(target, spareId)));
                place(other, target, localPath);
                return;
            }
            const QString oldLocation = m_rows[i].location;
            place(i, target, localPath);
            m_pChanges->relocated.append(RelocatedTrack(
                    TrackRef::fromFilePath(oldLocation, m_rows[i].trackId),
                    TrackRef::fromFilePath(target, spareId)));
            return;
        }
        const QString oldLocation = m_rows[i].location;
        const bool isMove = pathKey(oldLocation) != pathKey(target);
        place(i, target, localPath);
        if (isMove) {
            m_pChanges->relocated.append(RelocatedTrack(
                    TrackRef::fromFilePath(oldLocation, m_rows[i].trackId),
                    TrackRef::fromFilePath(target)));
        }
    }

    void place(int i, const QString& target, const QString& localPath) {
        Row& row = m_rows[i];
        if (pathKey(row.location) != pathKey(target)) {
            // A leftover without a track would block the path (it is unique).
            QSqlQuery query(m_database);
            query.prepare(QStringLiteral(
                    "DELETE FROM track_locations WHERE location = ? "
                    "AND id NOT IN (SELECT location FROM library)"));
            query.addBindValue(target);
            m_ok = execBound(&query, "clearing the path") && m_ok;
            query.prepare(QStringLiteral(
                    "UPDATE track_locations SET location = ?, directory = ?, filename = ? "
                    "WHERE id = ?"));
            query.addBindValue(target);
            query.addBindValue(directoryOf(target));
            query.addBindValue(fileNameOf(target));
            query.addBindValue(row.locationId);
            m_ok = execBound(&query, "changing the path") && m_ok;
            m_rowByLocation.remove(pathKey(row.location));
            m_rowByLocation.insert(pathKey(target), i);
            row.location = target;
        }
        setMissing(&row, false);
        if (localPath.isEmpty()) {
            forget(&row);
        } else {
            remember(&row, localPath, State::Here);
        }
    }

    void hide(int i, State state) {
        Row& row = m_rows[i];
        setMissing(&row, true);
        // Not in our table = a second track for a stem that has been on the laptop.
        remember(&row, row.localPath.isEmpty() ? row.location : row.localPath, state);
    }

    void setMissing(Row* pRow, bool isMissing) {
        if (pRow->isMissing == isMissing) {
            return;
        }
        QSqlQuery query(m_database);
        query.prepare(QStringLiteral("UPDATE track_locations SET fs_deleted = ? WHERE id = ?"));
        query.addBindValue(isMissing ? 1 : 0);
        query.addBindValue(pRow->locationId);
        m_ok = execBound(&query, "showing / hiding") && m_ok;
        pRow->isMissing = isMissing;
        m_pChanges->updated.insert(pRow->trackId);
        ++(isMissing ? m_pChanges->numHidden : m_pChanges->numShown);
    }

    void remember(Row* pRow, const QString& localPath, State state) {
        if (pRow->localPath == localPath && pRow->state == state) {
            return;
        }
        QSqlQuery query(m_database);
        query.prepare(QStringLiteral(
                "INSERT OR REPLACE INTO andy_drive_stem (location_id, local_location, state) "
                "VALUES (?, ?, ?)"));
        query.addBindValue(pRow->locationId);
        query.addBindValue(localPath);
        query.addBindValue(static_cast<int>(state));
        m_ok = execBound(&query, "remembering the stem") && m_ok;
        if (pRow->state != state) {
            m_pChanges->updated.insert(pRow->trackId);
        }
        pRow->localPath = localPath;
        pRow->state = state;
    }

    void forget(Row* pRow) {
        if (pRow->localPath.isEmpty()) {
            return;
        }
        QSqlQuery query(m_database);
        query.prepare(QStringLiteral("DELETE FROM andy_drive_stem WHERE location_id = ?"));
        query.addBindValue(pRow->locationId);
        m_ok = execBound(&query, "forgetting the stem") && m_ok;
        pRow->localPath.clear();
        pRow->state = State::Here;
    }

    bool isUntouched(int i) const {
        const TrackId id = m_rows[i].trackId;
        return !m_tracksInUse.contains(id) && drivestems::isUntouched(m_database, id);
    }

    void remove(int i) {
        Row& row = m_rows[i];
        kLogger.info() << "removing the second, untouched track of" << row.location;
        const std::pair<QString, QVariant> steps[] = {
                {QStringLiteral("DELETE FROM cues WHERE track_id = ?"), row.trackId.toVariant()},
                {QStringLiteral("DELETE FROM library WHERE id = ?"), row.trackId.toVariant()},
                {QStringLiteral("DELETE FROM track_locations WHERE id = ?"), row.locationId},
                {QStringLiteral("DELETE FROM andy_drive_stem WHERE location_id = ?"),
                        row.locationId}};
        for (const auto& [sql, value] : steps) {
            QSqlQuery query(m_database);
            query.prepare(sql);
            query.addBindValue(value);
            m_ok = execBound(&query, "removing the second track") && m_ok;
        }
        m_rowByLocation.remove(pathKey(row.location));
        m_pChanges->updated.remove(row.trackId);
        row.isRemoved = true;
    }

    const QSqlDatabase m_database;
    const Drive& m_drive;
    const QSet<TrackId>& m_tracksInUse;
    Changes* m_pChanges = nullptr;
    QList<Row> m_rows;
    QHash<QString, int> m_rowByLocation;
    bool m_ok = true;
};

} // namespace

QString pathKey(const QString& path) {
    return externaldrive::kPathCase == Qt::CaseInsensitive ? path.toLower() : path;
}

QList<FolderPair> pairFolders(const QStringList& musicDirs, const QString& driveMusicPath) {
    const QString drivePath = QDir::cleanPath(driveMusicPath);
    const QString driveName = QFileInfo(drivePath).fileName();
    const auto isDir = [](const QString& path) { return QFileInfo(path).isDir(); };

    QStringList localDirs;
    for (const QString& musicDir : musicDirs) {
        localDirs.append(QDir::cleanPath(musicDir));
    }
    QList<FolderPair> pairs;
    for (const QString& localDir : std::as_const(localDirs)) {
        const QString name = QFileInfo(localDir).fileName();
        if (!name.isEmpty() && isDir(withSlash(drivePath) + name)) {
            pairs.append(FolderPair{localDir, withSlash(drivePath) + name});
        }
    }
    if (!pairs.isEmpty()) {
        return pairs;
    }
    if (!driveName.isEmpty()) {
        for (const QString& localDir : std::as_const(localDirs)) {
            if (QFileInfo(localDir).fileName().compare(driveName, Qt::CaseInsensitive) == 0) {
                return {FolderPair{localDir, drivePath}};
            }
        }
        for (const QString& localDir : std::as_const(localDirs)) {
            const auto subDirs = QDir(localDir).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
            for (const QString& subDir : subDirs) {
                if (subDir.compare(driveName, Qt::CaseInsensitive) == 0) {
                    return {FolderPair{withSlash(localDir) + subDir, drivePath}};
                }
            }
        }
    }
    const auto driveSubDirs = QDir(drivePath).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QString& localDir : std::as_const(localDirs)) {
        for (const QString& subDir : driveSubDirs) {
            if (isDir(withSlash(localDir) + subDir)) {
                return {FolderPair{localDir, drivePath}};
            }
        }
    }
    return {};
}

Drive readDrive(const QStringList& musicDirs, const QString& musicPath) {
    Drive drive;
    if (musicPath.isEmpty()) {
        return drive;
    }
    drive.folders = pairFolders(musicDirs, musicPath);
    for (const FolderPair& pair : std::as_const(drive.folders)) {
        QDirIterator it(pair.driveDir, QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString path = it.next();
            if (!stemoriginal::isStemFileLocation(path) ||
                    it.fileName().startsWith(QStringLiteral("._"))) { // macOS leftovers
                continue;
            }
            const Stem stem{withSlash(pair.localDir) +
                            path.mid(withSlash(pair.driveDir).size()),
                    path};
            drive.stems.insert(pathKey(stem.localPath), stem);
        }
    }
    // Pulled out while reading: the list isn't complete, nothing may count as gone.
    if (!QFileInfo(musicPath).isDir()) {
        return Drive{};
    }
    drive.isThere = true;
    return drive;
}

bool ensureTable(const QSqlDatabase& database) {
    QSqlQuery query(database);
    if (!query.exec(QStringLiteral(
                "CREATE TABLE IF NOT EXISTS andy_drive_stem ("
                "location_id INTEGER PRIMARY KEY, " // track_locations.id
                "local_location TEXT NOT NULL, "
                "state INTEGER NOT NULL DEFAULT 0)"))) {
        kLogger.warning() << "could not create andy_drive_stem:" << query.lastError().text();
        return false;
    }
    return true;
}

QString notHiddenCondition() {
    return QStringLiteral(
            "library.location NOT IN "
            "(SELECT location_id FROM andy_drive_stem WHERE state = %1)")
            .arg(static_cast<int>(State::Away));
}

QString laptopPathColumn() {
    return QStringLiteral(
            "COALESCE((SELECT local_location FROM andy_drive_stem "
            "WHERE location_id = track_locations.id), track_locations.location)");
}

QString awayCondition() {
    return QStringLiteral(
            "track_locations.id IN "
            "(SELECT location_id FROM andy_drive_stem WHERE state = %1)")
            .arg(static_cast<int>(State::Away));
}

QString hereOrAwayCondition() {
    return QStringLiteral("(track_locations.fs_deleted = 0 OR ") + awayCondition() +
            QChar(')');
}

QString laptopPathOf(const QSqlDatabase& database, const QString& location) {
    QSqlQuery query(database);
    query.prepare(QStringLiteral(
            "SELECT andy_drive_stem.local_location FROM track_locations "
            "JOIN andy_drive_stem ON andy_drive_stem.location_id = track_locations.id "
            "WHERE track_locations.location = ?"));
    query.addBindValue(location);
    return execBound(&query, "looking up the place on the laptop") && query.next()
            ? query.value(0).toString()
            : location;
}

QHash<QString, TrackId> stemsOnlyOnDrive(const QSqlDatabase& database) {
    QHash<QString, TrackId> stems;
    QSqlQuery query(database);
    // Not the hidden second track of a stem that has one with a file on the laptop.
    query.prepare(QStringLiteral(
            "SELECT andy_drive_stem.local_location, library.id FROM andy_drive_stem "
            "JOIN library ON library.location = andy_drive_stem.location_id "
            "WHERE andy_drive_stem.state != ? AND library.mixxx_deleted = 0 "
            "AND NOT EXISTS (SELECT 1 FROM track_locations "
            "WHERE track_locations.location = andy_drive_stem.local_location "
            "AND track_locations.id != andy_drive_stem.location_id "
            "AND track_locations.fs_deleted = 0)"));
    query.addBindValue(static_cast<int>(State::Gone));
    if (execBound(&query, "listing the stems on the drive")) {
        while (query.next()) {
            stems.insert(pathKey(query.value(0).toString()), TrackId(query.value(1)));
        }
    }
    return stems;
}

Changes resolve(const QSqlDatabase& database,
        const Drive& drive,
        const QSet<TrackId>& tracksInUse) {
    SqlTransaction transaction(database);
    Changes changes;
    if (!Resolver(database, drive, tracksInUse).run(&changes)) {
        transaction.rollback();
        return {};
    }
    if (!transaction.commit()) {
        return {};
    }
    return changes;
}

bool rememberNewStem(const QSqlDatabase& database, const Stem& stem) {
    QSqlQuery query(database);
    query.prepare(QStringLiteral(
            "INSERT OR REPLACE INTO andy_drive_stem (location_id, local_location, state) "
            "SELECT id, ?, 0 FROM track_locations WHERE location = ?"));
    query.addBindValue(stem.localPath);
    query.addBindValue(stem.drivePath);
    return execBound(&query, "remembering the new stem");
}

bool isUntouched(const QSqlDatabase& database, TrackId trackId) {
    QSqlQuery cues(database);
    cues.prepare(QStringLiteral("SELECT label FROM cues WHERE track_id = ? AND hotcue >= 0"));
    cues.addBindValue(trackId.toVariant());
    if (!execBound(&cues, "looking for cues")) {
        return false;
    }
    while (cues.next()) {
        const QString label = cues.value(0).toString();
        const bool isSuggested = label.startsWith(bargrid::kUncheckedMark) &&
                !bargrid::markerKindsOf(label).isEmpty();
        if (!isSuggested) {
            return false;
        }
    }
    QSqlQuery query(database);
    query.prepare(QStringLiteral(
            "SELECT EXISTS(SELECT 1 FROM PlaylistTracks WHERE track_id = :id) "
            "OR EXISTS(SELECT 1 FROM crate_tracks WHERE track_id = :id) "
            "OR EXISTS(SELECT 1 FROM library WHERE id = :id "
            "AND (timesplayed > 0 OR rating > 0 OR bpm_lock > 0 OR mixxx_deleted > 0))"));
    query.bindValue(QStringLiteral(":id"), trackId.toVariant());
    return execBound(&query, "looking for playlists") && query.next() &&
            query.value(0).toInt() == 0;
}

bool relocateLocalDirectory(const QSqlDatabase& database,
        const QString& oldDir,
        const QString& newDir) {
    QSqlQuery query(database);
    query.prepare(QStringLiteral(
            "UPDATE andy_drive_stem "
            "SET local_location = :new || SUBSTR(local_location, LENGTH(:old) + 1) "
            "WHERE INSTR(local_location, :old || '/') = 1"));
    query.bindValue(QStringLiteral(":new"), newDir);
    query.bindValue(QStringLiteral(":old"), oldDir);
    return execBound(&query, "moving the music folder");
}

} // namespace mixxx::drivestems
