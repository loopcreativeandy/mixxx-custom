#include "library/practiceplays.h"

#include <gtest/gtest.h>

#include <QDateTime>
#include <QSqlError>
#include <QSqlQuery>
#include <QTimeZone>

#include "database/mixxxdb.h"
#include "library/dao/playlistdao.h"
#include "library/dao/trackdao.h"
#include "library/trackcollection.h"
#include "test/librarytest.h"

using namespace mixxx::practiceplays;

namespace {

// A local wall-clock time as the stored UTC History timestamp, so the tests
// don't depend on the machine's time zone.
QString utcFromLocal(int y, int m, int d, int hh, int mm = 0) {
    const QDateTime local(QDate(y, m, d), QTime(hh, mm), QTimeZone::LocalTime);
    return local.toUTC().toString(QStringLiteral("yyyy-MM-dd hh:mm:ss"));
}

class PracticePlaysTest : public MixxxDbTest {
  protected:
    PracticePlaysTest()
            : MixxxDbTest(true) {
        EXPECT_TRUE(MixxxDb::initDatabaseSchema(dbConnection()));
    }

    void exec(const QString& sql) {
        QSqlQuery query(dbConnection());
        EXPECT_TRUE(query.exec(sql)) << sql.toStdString();
    }

    void addTrack(int id, const QString& location) {
        exec(QStringLiteral("INSERT INTO track_locations (id, location, filename, directory) "
                            "VALUES (%1, '%2', 'f', 'd')")
                        .arg(id)
                        .arg(location));
        exec(QStringLiteral("INSERT INTO library (id, artist, title, location) "
                            "VALUES (%1, 'a', 't', %1)")
                        .arg(id));
    }

    void addPlaylist(int id, int hidden) {
        exec(QStringLiteral("INSERT INTO Playlists (id, name, hidden) VALUES (%1, 'p%1', %2)")
                        .arg(id)
                        .arg(hidden));
    }

    void addEntry(int playlistId, int trackId, int position, const QString& utc) {
        exec(QStringLiteral("INSERT INTO PlaylistTracks "
                            "(playlist_id, track_id, position, pl_datetime_added) "
                            "VALUES (%1, %2, %3, '%4')")
                        .arg(playlistId)
                        .arg(trackId)
                        .arg(position)
                        .arg(utc));
    }

    int countNonPractice(int trackId) {
        QSqlQuery query(dbConnection());
        EXPECT_TRUE(query.exec(QStringLiteral(
                "SELECT COUNT(*) FROM PlaylistTracks WHERE track_id = %1 AND %2")
                                       .arg(trackId)
                                       .arg(notPracticeCondition())));
        return query.next() ? query.value(0).toInt() : -1;
    }
};

} // namespace

TEST(PracticePlaysPureTest, SongKeyJoinsStemAndOriginal) {
    EXPECT_EQ(QStringLiteral("artist - title"),
            songKey(QStringLiteral("/music/stems/Artist - Title.stem.m4a")));
    EXPECT_EQ(QStringLiteral("artist - title"),
            songKey(QStringLiteral("/music/Artist - Title.mp3")));
    EXPECT_NE(songKey(QStringLiteral("/music/Artist - Title (Remix).mp3")),
            songKey(QStringLiteral("/music/Artist - Title.mp3")));
    EXPECT_TRUE(songKey(QString()).isEmpty());
}

TEST(PracticePlaysPureTest, DayStartsAtSix) {
    EXPECT_EQ(QDate(2026, 12, 8), playDay(utcFromLocal(2026, 12, 9, 5, 59)));
    EXPECT_EQ(QDate(2026, 12, 9), playDay(utcFromLocal(2026, 12, 9, 6, 0)));
    EXPECT_FALSE(playDay(QStringLiteral("garbage")).isValid());
}

TEST(PracticePlaysPureTest, OncePerDayAndStemPlusOriginalAddUp) {
    const QString orig = QStringLiteral("/m/A - B.mp3");
    const QString stem = QStringLiteral("/m/stems/A - B.stem.mp4");
    const QList<HistoryPlay> plays = {
            // Night gig: 23:00 and 02:00 = one day; stem + original the same night.
            {orig, utcFromLocal(2026, 3, 1, 23, 0)},
            {stem, utcFromLocal(2026, 3, 2, 2, 0)},
            {orig, utcFromLocal(2026, 3, 1, 23, 30)},
            // Another day, stem only.
            {stem, utcFromLocal(2026, 5, 5, 20, 0)},
            // Other year: not counted (1 Jan 03:00 still belongs to 31 Dec 2025).
            {orig, utcFromLocal(2026, 1, 1, 3, 0)},
            {orig, utcFromLocal(2027, 1, 1, 7, 0)},
            {QStringLiteral("/m/Other.mp3"), utcFromLocal(2026, 6, 1, 21, 0)},
    };
    const auto counts = countPlaysPerSong(plays, 2026);
    EXPECT_EQ(2, counts.value(songKey(orig)));
    EXPECT_EQ(2, counts.value(songKey(stem)));
    EXPECT_EQ(1, counts.value(songKey(QStringLiteral("/m/Other.mp3"))));
    EXPECT_EQ(2, counts.size());
}

TEST_F(PracticePlaysTest, MarkNewestEntryAndSkipItEverywhere) {
    addTrack(1, QStringLiteral("/m/A - B.mp3"));
    addTrack(2, QStringLiteral("/m/stems/A - B.stem.mp4"));
    addPlaylist(10, PlaylistDAO::PLHT_SET_LOG);
    addPlaylist(11, PlaylistDAO::PLHT_NOT_HIDDEN);
    addEntry(10, 1, 1, utcFromLocal(2026, 4, 1, 21, 0)); // real
    addEntry(10, 2, 2, utcFromLocal(2026, 4, 2, 21, 0)); // practice
    addEntry(11, 1, 1, utcFromLocal(2026, 4, 3, 21, 0)); // normal playlist, not History

    ASSERT_TRUE(markNewestEntryAsPractice(dbConnection(), 10, TrackId(QVariant(2))));
    EXPECT_FALSE(markNewestEntryAsPractice(dbConnection(), 10, TrackId(QVariant(99))));

    EXPECT_EQ(QSet<int>{2}, practicePositions(dbConnection(), 10));
    EXPECT_TRUE(practicePositions(dbConnection(), 11).isEmpty());
    EXPECT_EQ(2, countNonPractice(1));
    EXPECT_EQ(0, countNonPractice(2));

    const auto plays = PlaysThisYear::loadHistoryPlays(dbConnection(), 2026);
    ASSERT_EQ(1, plays.size()); // practice entry + normal playlist left out
    EXPECT_EQ(QStringLiteral("/m/A - B.mp3"), plays.first().location);
}

TEST_F(PracticePlaysTest, ReusedRowIdDoesNotInheritPracticeMark) {
    addTrack(1, QStringLiteral("/m/A - B.mp3"));
    addPlaylist(10, PlaylistDAO::PLHT_SET_LOG);
    addEntry(10, 1, 1, utcFromLocal(2026, 4, 1, 21, 0));
    ASSERT_TRUE(markNewestEntryAsPractice(dbConnection(), 10, TrackId(QVariant(1))));
    EXPECT_EQ(0, countNonPractice(1));
    // The practice entry is deleted; SQLite hands its id to the next real play.
    exec(QStringLiteral("DELETE FROM PlaylistTracks"));
    addEntry(10, 1, 1, utcFromLocal(2026, 4, 1, 22, 0));
    EXPECT_EQ(1, countNonPractice(1));
    EXPECT_TRUE(practicePositions(dbConnection(), 10).isEmpty());
}

TEST_F(PracticePlaysTest, OwnTableOnly) {
    QSqlQuery before(dbConnection());
    ASSERT_TRUE(before.exec(QStringLiteral(
            "SELECT COUNT(*) FROM sqlite_master WHERE name NOT LIKE 'andy_%' "
            "AND name NOT LIKE 'idx_andy_%'")));
    ASSERT_TRUE(before.next());
    const int official = before.value(0).toInt();
    ASSERT_TRUE(ensureTable(dbConnection()));
    ASSERT_TRUE(ensureTable(dbConnection()));
    QSqlQuery after(dbConnection());
    ASSERT_TRUE(after.exec(QStringLiteral(
            "SELECT COUNT(*) FROM sqlite_master WHERE name NOT LIKE 'andy_%' "
            "AND name NOT LIKE 'idx_andy_%'")));
    ASSERT_TRUE(after.next());
    EXPECT_EQ(official, after.value(0).toInt());
}

namespace {

class PracticePlaysRebuildTest : public LibraryTest {
  protected:
    void exec(const QString& sql) {
        QSqlQuery query(internalCollection()->database());
        EXPECT_TRUE(query.exec(sql)) << sql.toStdString();
    }
    int timesPlayed(int id) {
        QSqlQuery query(internalCollection()->database());
        EXPECT_TRUE(query.exec(
                QStringLiteral("SELECT timesplayed FROM library WHERE id = %1").arg(id)));
        return query.next() ? query.value(0).toInt() : -1;
    }
};

} // namespace

// Mixxx rebuilds play counts from the History when History entries are
// removed - practice entries must not count there (CP197).
TEST_F(PracticePlaysRebuildTest, RebuildSkipsPracticeEntries) {
    exec(QStringLiteral("INSERT INTO track_locations (id, location, filename, directory) "
                        "VALUES (1, '/m/A.mp3', 'A.mp3', '/m'), (2, '/m/B.mp3', 'B.mp3', '/m')"));
    exec(QStringLiteral("INSERT INTO library (id, artist, title, location, timesplayed) "
                        "VALUES (1, 'a', 'A', 1, 9), (2, 'b', 'B', 2, 9)"));
    exec(QStringLiteral("INSERT INTO Playlists (id, name, hidden) VALUES (10, 'h', %1)")
                    .arg(PlaylistDAO::PLHT_SET_LOG));
    exec(QStringLiteral("INSERT INTO PlaylistTracks (playlist_id, track_id, position, "
                        "pl_datetime_added) VALUES "
                        "(10, 1, 1, '2026-04-01 20:00:00'), "
                        "(10, 1, 2, '2026-04-02 20:00:00'), "
                        "(10, 2, 3, '2026-04-03 20:00:00')"));
    ASSERT_TRUE(markNewestEntryAsPractice(
            internalCollection()->database(), 10, TrackId(QVariant(1))));
    ASSERT_TRUE(markNewestEntryAsPractice(
            internalCollection()->database(), 10, TrackId(QVariant(2))));

    ASSERT_TRUE(internalCollection()->getTrackDAO().updatePlayCounterFromPlayedHistory(
            QSet<TrackId>{TrackId(QVariant(1)), TrackId(QVariant(2))}));
    EXPECT_EQ(1, timesPlayed(1)); // one real + one practice
    EXPECT_EQ(0, timesPlayed(2)); // practice only
}

TEST_F(PracticePlaysTest, SqlFunctionSortsByPlaysThisYear) {
    // Built without direct SQLite access there is no function - nothing to test.
    if (!installSqlFunction(dbConnection())) {
        GTEST_SKIP() << "no SQLite function support in this build";
    }
    const int year = currentPlayYear();
    addTrack(1, QStringLiteral("/m/One.mp3"));             // 1 day
    addTrack(2, QStringLiteral("/m/Two.mp3"));             // 3 days (2 + stem 1)
    addTrack(3, QStringLiteral("/m/stems/Two.stem.mp4"));  // shares Two's count
    addTrack(4, QStringLiteral("/m/Never.mp3"));           // 0
    addTrack(5, QStringLiteral("/m/Practised.mp3"));       // practice only -> 0
    addPlaylist(10, PlaylistDAO::PLHT_SET_LOG);
    addEntry(10, 1, 1, utcFromLocal(year, 1, 10, 21));
    addEntry(10, 2, 2, utcFromLocal(year, 1, 10, 22));
    addEntry(10, 2, 3, utcFromLocal(year, 1, 11, 2)); // before 06:00 = still Jan 10
    addEntry(10, 2, 4, utcFromLocal(year, 1, 12, 21));
    addEntry(10, 3, 5, utcFromLocal(year, 1, 13, 21));
    addEntry(10, 5, 6, utcFromLocal(year, 1, 14, 21));
    addEntry(10, 5, 7, utcFromLocal(year, 1, 15, 21));
    ASSERT_TRUE(markNewestEntryAsPractice(dbConnection(), 10, TrackId(QVariant(5))));
    // Mark the other Practised entry too.
    exec(QStringLiteral("INSERT INTO andy_practice_plays "
                        "SELECT id, track_id, pl_datetime_added FROM PlaylistTracks "
                        "WHERE track_id = 5 AND position = 6"));

    // Cache empty -> the function's first call reads the History itself
    // (nested SELECT on the same connection while the outer one runs).
    PlaysThisYear::invalidate();
    QSqlQuery query(dbConnection());
    ASSERT_TRUE(query.exec(QStringLiteral(
            "SELECT library.id, andy_plays_this_year(track_locations.location) AS p "
            "FROM library JOIN track_locations ON library.location = track_locations.id "
            "ORDER BY cast(p as integer) DESC, library.id")))
            << query.lastError().text().toStdString();
    QList<int> ids;
    QList<int> plays;
    while (query.next()) {
        ids.append(query.value(0).toInt());
        plays.append(query.value(1).toInt());
    }
    EXPECT_EQ((QList<int>{2, 3, 1, 4, 5}), ids);
    EXPECT_EQ((QList<int>{3, 3, 1, 0, 0}), plays);

    // A new real play shows up after invalidate(), as after a play in Mixxx.
    addEntry(10, 1, 8, utcFromLocal(year, 1, 20, 21));
    addEntry(10, 1, 9, utcFromLocal(year, 1, 21, 21));
    addEntry(10, 1, 10, utcFromLocal(year, 1, 22, 21));
    PlaysThisYear::invalidate();
    ASSERT_TRUE(query.exec(QStringLiteral(
            "SELECT library.id FROM library "
            "JOIN track_locations ON library.location = track_locations.id "
            "ORDER BY andy_plays_this_year(track_locations.location) DESC, library.id "
            "LIMIT 1")));
    ASSERT_TRUE(query.next());
    EXPECT_EQ(1, query.value(0).toInt());
}
