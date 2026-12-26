// andy-custom: the track lists around the library (audit 2026-12-24 part 7).
#include <gtest/gtest.h>

#include <QJsonArray>
#include <QJsonObject>
#include <QSqlQuery>

#include "library/basetrackcache.h"
#include "library/dao/playlistdao.h"
#include "library/dao/trackschema.h"
#include "library/librarytablemodel.h"
#include "library/playlisttablemodel.h"
#include "library/practiceplays.h"
#include "library/trackset/unsynced/unsyncedtablemodel.h"
#include "test/librarytest.h"
#include "test/playerinfofortest.h"
#include "track/track.h"

namespace {

class LibraryListsTest : public LibraryTest {
  protected:
    void exec(const QString& sql) {
        QSqlQuery query(internalCollection()->database());
        EXPECT_TRUE(query.exec(sql)) << sql.toStdString();
    }

    int count(const QString& sql) {
        QSqlQuery query(internalCollection()->database());
        EXPECT_TRUE(query.exec(sql)) << sql.toStdString();
        return query.next() ? query.value(0).toInt() : -1;
    }

    /// `days` evenings this year with this song in the History.
    void addPlays(TrackId trackId, int days) {
        const int year = mixxx::practiceplays::currentPlayYear();
        for (int day = 1; day <= days; ++day) {
            exec(QStringLiteral("INSERT INTO PlaylistTracks (playlist_id, track_id, position, "
                                "pl_datetime_added) VALUES (900, %1, %2, '%3-01-%4 20:00:00')")
                            .arg(trackId.toString())
                            .arg(++m_position)
                            .arg(year)
                            .arg(day + 1, 2, 10, QLatin1Char('0')));
        }
    }

    PlayerInfoForTest m_playerInfo;
    int m_position = 0;
};

} // namespace

// Andy sorts the library by "Plays this year" while songs are on the decks: a
// song with changes that are not saved yet stays where its number belongs.
TEST_F(LibraryListsTest, EditedSongKeepsItsPlaceInPlaysThisYear) {
    if (!mixxx::practiceplays::installSqlFunction(internalCollection()->database())) {
        GTEST_SKIP() << "no SQLite function support in this build";
    }
    const QStringList columns = {LIBRARYTABLE_ID,
            LIBRARYTABLE_TITLE,
            TRACKLOCATIONSTABLE_LOCATION,
            LIBRARYTABLE_PLAYS_THIS_YEAR};
    exec(QStringLiteral(
            "CREATE TEMPORARY VIEW lists_cache_view AS SELECT library.id, library.title, "
            "track_locations.location, andy_plays_this_year(track_locations.location) "
            "AS andy_plays_this_year FROM library "
            "INNER JOIN track_locations ON library.location = track_locations.id"));
    const auto pCache = QSharedPointer<BaseTrackCache>::create(internalCollection(),
            QStringLiteral("lists_cache_view"),
            LIBRARYTABLE_ID,
            columns,
            QStringList{LIBRARYTABLE_TITLE},
            true);
    internalCollection()->connectTrackSource(pCache);

    // Added first, then loaded from the library like a song that goes on a deck.
    const auto load = [&](const QString& suffix) {
        TrackPointer pAdded = getOrAddTrackByLocation(getTestFile(suffix));
        const TrackId trackId = pAdded ? pAdded->getId() : TrackId();
        pAdded.reset();
        return trackCollectionManager()->getTrackById(trackId);
    };
    const TrackPointer pTwo = load(QStringLiteral("-jpg.mp3"));
    const TrackPointer pNine = load(QStringLiteral("-png.mp3"));
    const TrackPointer pTwelve = load(QStringLiteral("-vbr.mp3"));
    ASSERT_TRUE(pTwo && pNine && pTwelve);
    exec(QStringLiteral("INSERT INTO Playlists (id, name, hidden) VALUES (900, 'h', %1)")
                    .arg(PlaylistDAO::PLHT_SET_LOG));
    addPlays(pTwo->getId(), 2);
    addPlays(pNine->getId(), 9);
    addPlays(pTwelve->getId(), 12);
    mixxx::practiceplays::PlaysThisYear::invalidate();

    LibraryTableModel model(nullptr, trackCollectionManager(), "mixxx.db.model.library");
    const int column = model.fieldIndex(ColumnCache::COLUMN_LIBRARYTABLE_PLAYS_THIS_YEAR);
    ASSERT_GE(column, 0);
    const auto order = [&](Qt::SortOrder sortOrder) {
        model.setSort(column, sortOrder);
        model.select();
        QList<TrackId> ids;
        for (int row = 0; row < model.rowCount(); ++row) {
            ids.append(model.getTrackId(model.index(row, 0)));
        }
        return ids;
    };
    const QList<TrackId> down{pTwelve->getId(), pNine->getId(), pTwo->getId()};
    const QList<TrackId> up{pTwo->getId(), pNine->getId(), pTwelve->getId()};
    // One song after the other with an unsaved change.
    for (const TrackPointer& pTrack : {pNine, pTwelve}) {
        pTrack->setTitle(QStringLiteral("changed"));
        ASSERT_TRUE(pTrack->isDirty());
        EXPECT_EQ(down, order(Qt::DescendingOrder));
        EXPECT_EQ(up, order(Qt::AscendingOrder));
        trackCollectionManager()->saveTrack(pTrack);
    }
    internalCollection()->disconnectTrackSource();
}

// The side pane after its x: no playlist in it. A song dropped there must not
// end up in a playlist that does not exist.
TEST_F(LibraryListsTest, EmptySidePaneTakesNoSongs) {
    const TrackPointer pTrack = getOrAddTrackByLocation(getTestFile(QStringLiteral("-jpg.mp3")));
    ASSERT_TRUE(pTrack);
    PlaylistTableModel model(nullptr, trackCollectionManager(), "mixxx.db.model.andys_pane");
    model.selectPlaylist(0); // = WAndysPlaylistPane::slotUnloadPlaylist()
    model.select();
    EXPECT_TRUE(model.isLocked()); // the table refuses drops and Ctrl+V
    EXPECT_EQ(0, model.addTracksWithTrackIds(QModelIndex(), {pTrack->getId()}, nullptr));
    EXPECT_EQ(0, model.rowCount());
    EXPECT_EQ(0, count(QStringLiteral("SELECT COUNT(*) FROM PlaylistTracks")));

    // A real playlist still takes it.
    const int playlistId =
            internalCollection()->getPlaylistDAO().createPlaylist(QStringLiteral("set"));
    model.selectPlaylist(playlistId);
    model.select();
    EXPECT_FALSE(model.isLocked());
    EXPECT_EQ(1, model.addTracksWithTrackIds(QModelIndex(), {pTrack->getId()}, nullptr));
}

// "Unsynced" says what is waiting, also for a BPM or key change.
TEST_F(LibraryListsTest, UnsyncedNamesBpmAndKeyChanges) {
    QJsonObject approved;
    approved[QStringLiteral("time")] = QStringLiteral("2026-12-24T08:15:00");
    approved[QStringLiteral("bpm")] = 95.25;
    approved[QStringLiteral("bpm_conf")] = QStringLiteral("high");
    EXPECT_QSTRING_EQ(QStringLiteral("26-12-24 08:15  95.25 BPM"),
            UnsyncedTableModel::describeEdits({approved}));

    QJsonObject tagged;
    tagged[QStringLiteral("time")] = QStringLiteral("2026-12-24T08:10:00");
    tagged[QStringLiteral("add")] = QJsonArray{QStringLiteral("Pop!")};
    QJsonObject key;
    key[QStringLiteral("time")] = QStringLiteral("2026-12-24T08:20:00");
    key[QStringLiteral("key")] = QStringLiteral("Am");
    key[QStringLiteral("key_conf")] = QStringLiteral("low");
    EXPECT_QSTRING_EQ(QStringLiteral("26-12-24 08:20  +Pop!, key Am"),
            UnsyncedTableModel::describeEdits({tagged, key}));
}
