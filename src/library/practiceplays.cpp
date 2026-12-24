#include "library/practiceplays.h"

#include <QDateTime>
#include <QFileInfo>
#include <QSqlDriver>
#include <QSqlError>
#include <QSqlQuery>
#include <QTimeZone>

#include "library/dao/playlistdao.h"
#include "library/stemoriginal.h"
#include "util/logger.h"

#ifdef __SQLITE3__
#include <sqlite3.h>
#endif // __SQLITE3__

namespace mixxx {
namespace practiceplays {

namespace {

const Logger kLogger("PracticePlays");

/// The play day starts at 06:00 local time.
constexpr qint64 kDayStartOffsetSecs = 6 * 3600;

bool practiceTableExists(const QSqlDatabase& database) {
    QSqlQuery query(database);
    return query.exec(QStringLiteral(
                   "SELECT 1 FROM sqlite_master "
                   "WHERE type = 'table' AND name = 'andy_practice_plays'")) &&
            query.next();
}

#ifdef __SQLITE3__
// andy_plays_this_year(location). The user data is the Qt connection name
// (a QString owned by SQLite, freed with the connection). Runs in the thread
// that executes the query, i.e. the connection's own thread. The first call
// after an invalidate() reads the History with a nested SELECT on the same
// connection - SQLite allows that inside a function, it only reads.
void sqlitePlaysThisYear(sqlite3_context* pContext, int argc, sqlite3_value** argv) {
    const auto* pConnectionName = static_cast<const QString*>(sqlite3_user_data(pContext));
    if (argc != 1 || !pConnectionName || sqlite3_value_type(argv[0]) == SQLITE_NULL) {
        sqlite3_result_int(pContext, 0);
        return;
    }
    const auto* pText = reinterpret_cast<const char*>(sqlite3_value_text(argv[0]));
    const int bytes = sqlite3_value_bytes(argv[0]);
    const QSqlDatabase database = QSqlDatabase::database(*pConnectionName, false);
    if (!pText || !database.isValid()) {
        sqlite3_result_int(pContext, 0);
        return;
    }
    sqlite3_result_int(pContext,
            PlaysThisYear::playsFor(database, QString::fromUtf8(pText, bytes)));
}

void deleteConnectionName(void* pData) {
    delete static_cast<QString*>(pData);
}
#endif // __SQLITE3__

} // namespace

QHash<QString, int> PlaysThisYear::s_playsBySong;
int PlaysThisYear::s_year = 0;
bool PlaysThisYear::s_valid = false;

bool ensureTable(const QSqlDatabase& database) {
    QSqlQuery query(database);
    if (!query.exec(QStringLiteral(
                "CREATE TABLE IF NOT EXISTS andy_practice_plays ("
                "playlist_track_id INTEGER NOT NULL, "
                "track_id INTEGER NOT NULL, "
                "pl_datetime_added TEXT)"))) {
        kLogger.warning() << "could not create andy_practice_plays:"
                          << query.lastError().text();
        return false;
    }
    query.exec(QStringLiteral(
            "CREATE INDEX IF NOT EXISTS idx_andy_practice_plays_pt "
            "ON andy_practice_plays (playlist_track_id)"));
    return true;
}

bool markNewestEntryAsPractice(
        const QSqlDatabase& database, int playlistId, TrackId trackId) {
    if (!trackId.isValid() || !ensureTable(database)) {
        return false;
    }
    QSqlQuery query(database);
    query.prepare(QStringLiteral(
            "INSERT INTO andy_practice_plays "
            "(playlist_track_id, track_id, pl_datetime_added) "
            "SELECT id, track_id, pl_datetime_added FROM PlaylistTracks "
            "WHERE playlist_id = :playlistId AND track_id = :trackId "
            "ORDER BY id DESC LIMIT 1"));
    query.bindValue(QStringLiteral(":playlistId"), playlistId);
    query.bindValue(QStringLiteral(":trackId"), trackId.toVariant());
    if (!query.exec()) {
        kLogger.warning() << "could not mark practice play:" << query.lastError().text();
        return false;
    }
    return query.numRowsAffected() == 1;
}

QString notPracticeCondition(const QString& alias) {
    // IS: pl_datetime_added may be NULL in very old History entries.
    return QStringLiteral(
            "NOT EXISTS (SELECT 1 FROM andy_practice_plays ap "
            "WHERE ap.playlist_track_id = %1.id "
            "AND ap.track_id = %1.track_id "
            "AND ap.pl_datetime_added IS %1.pl_datetime_added)")
            .arg(alias);
}

QSet<int> practicePositions(const QSqlDatabase& database, int playlistId) {
    QSet<int> positions;
    if (!ensureTable(database)) {
        return positions;
    }
    QSqlQuery query(database);
    query.prepare(QStringLiteral(
            "SELECT pt.position FROM PlaylistTracks pt "
            "WHERE pt.playlist_id = :playlistId AND NOT (%1)")
                    .arg(notPracticeCondition(QStringLiteral("pt"))));
    query.bindValue(QStringLiteral(":playlistId"), playlistId);
    if (!query.exec()) {
        kLogger.warning() << "could not read practice positions:" << query.lastError().text();
        return positions;
    }
    while (query.next()) {
        positions.insert(query.value(0).toInt());
    }
    return positions;
}

QString songKey(const QString& location) {
    if (location.isEmpty()) {
        return {};
    }
    QString base = mixxx::stemoriginal::stemBaseName(location);
    if (base.isEmpty()) {
        const QString fileName = QFileInfo(location).fileName();
        const int dotIndex = fileName.lastIndexOf(QChar('.'));
        base = dotIndex > 0 ? fileName.left(dotIndex) : fileName;
    }
    return base.toLower();
}

QDate playDay(const QString& utcTimestamp) {
    QDateTime utc = QDateTime::fromString(utcTimestamp, Qt::ISODate);
    if (!utc.isValid()) {
        utc = QDateTime::fromString(utcTimestamp, QStringLiteral("yyyy-MM-dd hh:mm:ss"));
    }
    if (!utc.isValid()) {
        return {};
    }
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    utc.setTimeZone(QTimeZone::UTC);
#else
    utc.setTimeSpec(Qt::UTC);
#endif
    return utc.toLocalTime().addSecs(-kDayStartOffsetSecs).date();
}

int currentPlayYear() {
    return QDateTime::currentDateTime().addSecs(-kDayStartOffsetSecs).date().year();
}

QHash<QString, int> countPlaysPerSong(const QList<HistoryPlay>& plays, int year) {
    QHash<QString, QSet<QDate>> daysBySong;
    for (const auto& play : plays) {
        const QDate day = playDay(play.utcTimestamp);
        if (!day.isValid() || day.year() != year) {
            continue;
        }
        const QString key = songKey(play.location);
        if (key.isEmpty()) {
            continue;
        }
        daysBySong[key].insert(day);
    }
    QHash<QString, int> result;
    result.reserve(daysBySong.size());
    for (auto it = daysBySong.cbegin(); it != daysBySong.cend(); ++it) {
        result.insert(it.key(), static_cast<int>(it.value().size()));
    }
    return result;
}

QList<HistoryPlay> PlaysThisYear::loadHistoryPlays(const QSqlDatabase& database, int year) {
    QList<HistoryPlay> plays;
    // Read-only on purpose (no CREATE TABLE): this also runs inside the
    // andy_plays_this_year() SQL function. No table yet = no practice plays.
    const QString notPractice = practiceTableExists(database)
            ? notPracticeCondition()
            : QStringLiteral("1");
    // UTC window a little wider than the local year; playDay() decides.
    const QString from = QStringLiteral("%1-12-30").arg(year - 1);
    const QString to = QStringLiteral("%1-01-02").arg(year + 1);
    QSqlQuery query(database);
    query.setForwardOnly(true);
    query.prepare(QStringLiteral(
            "SELECT track_locations.location, PlaylistTracks.pl_datetime_added "
            "FROM PlaylistTracks "
            "JOIN Playlists ON Playlists.id = PlaylistTracks.playlist_id "
            "JOIN library ON library.id = PlaylistTracks.track_id "
            "JOIN track_locations ON track_locations.id = library.location "
            "WHERE Playlists.hidden = :setLog "
            "AND PlaylistTracks.pl_datetime_added >= :from "
            "AND PlaylistTracks.pl_datetime_added < :to "
            "AND %1")
                    .arg(notPractice));
    query.bindValue(QStringLiteral(":setLog"), PlaylistDAO::PLHT_SET_LOG);
    query.bindValue(QStringLiteral(":from"), from);
    query.bindValue(QStringLiteral(":to"), to);
    if (!query.exec()) {
        kLogger.warning() << "could not read the History:" << query.lastError().text();
        return plays;
    }
    while (query.next()) {
        plays.append(HistoryPlay{query.value(0).toString(), query.value(1).toString()});
    }
    return plays;
}

void PlaysThisYear::refresh(const QSqlDatabase& database) {
    const int year = currentPlayYear();
    s_playsBySong = countPlaysPerSong(loadHistoryPlays(database, year), year);
    s_year = year;
    s_valid = true;
}

int PlaysThisYear::playsFor(const QSqlDatabase& database, const QString& location) {
    if (!s_valid || s_year != currentPlayYear()) {
        refresh(database);
    }
    return s_playsBySong.value(songKey(location), 0);
}

bool installSqlFunction(const QSqlDatabase& database) {
#ifdef __SQLITE3__
    if (!database.isOpen() || !database.driver()) {
        return false;
    }
    const QVariant handleVariant = database.driver()->handle();
    if (!handleVariant.isValid() || qstrcmp(handleVariant.typeName(), "sqlite3*") != 0) {
        return false;
    }
    sqlite3* pHandle = *static_cast<sqlite3* const*>(handleVariant.constData());
    if (!pHandle) {
        return false;
    }
    // Not SQLITE_DETERMINISTIC: the value changes with every real play.
    const int result = sqlite3_create_function_v2(pHandle,
            "andy_plays_this_year",
            1,
            SQLITE_UTF8,
            new QString(database.connectionName()),
            sqlitePlaysThisYear,
            nullptr,
            nullptr,
            deleteConnectionName);
    if (result != SQLITE_OK) {
        kLogger.warning() << "could not install andy_plays_this_year():" << result;
        return false;
    }
    return true;
#else
    Q_UNUSED(database);
    return false;
#endif // __SQLITE3__
}

void PlaysThisYear::invalidate() {
    s_valid = false;
}

} // namespace practiceplays
} // namespace mixxx
