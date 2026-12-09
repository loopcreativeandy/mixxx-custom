#include "library/practiceplays.h"

#include <QDateTime>
#include <QFileInfo>
#include <QSqlError>
#include <QSqlQuery>
#include <QTimeZone>

#include "library/dao/playlistdao.h"
#include "library/stemoriginal.h"
#include "util/logger.h"

namespace mixxx {
namespace practiceplays {

namespace {

const Logger kLogger("PracticePlays");

/// The play day starts at 06:00 local time.
constexpr qint64 kDayStartOffsetSecs = 6 * 3600;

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
    utc.setTimeZone(QTimeZone::UTC);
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
    if (!ensureTable(database)) {
        return plays;
    }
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
                    .arg(notPracticeCondition()));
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

void PlaysThisYear::invalidate() {
    s_valid = false;
}

} // namespace practiceplays
} // namespace mixxx
