#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "test/librarytest.h"
#include "track/globaltrackcache.h"
#include "track/track.h"

using ::testing::UnorderedElementsAre;

class TrackDAOTest : public LibraryTest {
};


TEST_F(TrackDAOTest, detectMovedTracks) {
    TrackDAO& trackDAO = internalCollection()->getTrackDAO();

    QString filename = QStringLiteral("file.mp3");

    mixxx::FileInfo oldFile(QDir(QDir::tempPath() + QStringLiteral("/old/dir1")), filename);
    mixxx::FileInfo newFile(QDir(QDir::tempPath() + QStringLiteral("/new/dir1")), filename);
    mixxx::FileInfo otherFile(QDir(QDir::tempPath() + QStringLiteral("/new")), filename);

    TrackPointer pOldTrack = Track::newTemporary(mixxx::FileAccess(oldFile));
    TrackPointer pNewTrack = Track::newTemporary(mixxx::FileAccess(newFile));
    TrackPointer pOtherTrack = Track::newTemporary(mixxx::FileAccess(otherFile));

    // Arbitrary duration
    pOldTrack->setDuration(135);
    pNewTrack->setDuration(135.7);
    pOtherTrack->setDuration(135.7);

    TrackId oldId = internalCollection()->addTrack(pOldTrack, false);
    TrackId newId = internalCollection()->addTrack(pNewTrack, false);
    internalCollection()->addTrack(pOtherTrack, false);

    // Mark as missing
    QSqlQuery query(dbConnection());
    query.prepare("UPDATE track_locations SET fs_deleted=1 WHERE location=:location");
    query.bindValue(":location", oldFile.location());
    query.exec();

    QList<RelocatedTrack> relocatedTracks;
    QStringList addedTracks(newFile.location());
    bool cancel = false;
    trackDAO.detectMovedTracks(&relocatedTracks, addedTracks, &cancel);

    QSet<TrackId> updatedTrackIds;
    QSet<TrackId> removedTrackIds;
    for (const auto& relocatedTrack : std::as_const(relocatedTracks)) {
        updatedTrackIds.insert(relocatedTrack.updatedTrackRef().getId());
        removedTrackIds.insert(relocatedTrack.deletedTrackId());
    }

    EXPECT_THAT(updatedTrackIds, UnorderedElementsAre(oldId));
    EXPECT_THAT(removedTrackIds, UnorderedElementsAre(newId));

    QSet<QString> trackLocations = trackDAO.getAllTrackLocations();
    EXPECT_THAT(trackLocations, UnorderedElementsAre(newFile.location(), otherFile.location()));
}

// Andy: hidden tracks stay out of it when files are moved. The file belongs to
// the visible track, and the hidden one keeps its place in the play history.
TEST_F(TrackDAOTest, movedFileGoesToTheVisibleTrackNotToAHiddenOne) {
    const QString filename = QStringLiteral("song.stem.m4a");
    const QString tempPath = QDir::tempPath();
    const mixxx::FileInfo hiddenFile(QDir(tempPath + QStringLiteral("/old")), filename);
    const mixxx::FileInfo lostFile(QDir(tempPath + QStringLiteral("/lost")), filename);
    const mixxx::FileInfo visibleFile(QDir(tempPath + QStringLiteral("/stems")), filename);
    const mixxx::FileInfo movedFile(QDir(tempPath + QStringLiteral("/stems/sub")), filename);

    const auto exec = [this](const QString& sql) {
        QSqlQuery query(dbConnection());
        EXPECT_TRUE(query.exec(sql)) << qPrintable(sql);
        return query.next() ? query.value(0).toString() : QString();
    };
    const auto add = [&exec](const mixxx::FileInfo& file, double duration) {
        exec(QStringLiteral("INSERT INTO track_locations "
                            "(location, filename, directory, filesize, fs_deleted) "
                            "VALUES ('%1', '%2', '%3', 1000, 0)")
                        .arg(file.location(), file.fileName(), file.locationPath()));
        exec(QStringLiteral("INSERT INTO library (location, duration, mixxx_deleted) "
                            "SELECT id, %1, 0 FROM track_locations WHERE location='%2'")
                        .arg(QString::number(duration), file.location()));
        return TrackId(QVariant(exec(QStringLiteral(
                "SELECT library.id FROM library "
                "INNER JOIN track_locations ON library.location=track_locations.id "
                "WHERE track_locations.location='%1'")
                        .arg(file.location())).toInt()));
    };
    const auto locationOf = [&exec](TrackId id) {
        return exec(QStringLiteral(
                "SELECT track_locations.location FROM library "
                "INNER JOIN track_locations ON library.location=track_locations.id "
                "WHERE library.id=%1")
                        .arg(id.toString()));
    };

    // The older, hidden one is about a second shorter, but close enough to the
    // file to be taken for it.
    const TrackId hiddenId = add(hiddenFile, 199.6);
    const TrackId lostId = add(lostFile, 200.7); // visible too, lost long ago
    const TrackId visibleId = add(visibleFile, 200.7);
    const TrackId movedId = add(movedFile, 200.5);
    exec(QStringLiteral("UPDATE library SET mixxx_deleted=1 WHERE id=%1").arg(hiddenId.toString()));
    exec(QStringLiteral("UPDATE track_locations SET fs_deleted=1 "
                        "WHERE location IN ('%1','%2','%3')")
                    .arg(hiddenFile.location(), lostFile.location(), visibleFile.location()));
    exec(QStringLiteral("INSERT INTO Playlists (id, name, position, hidden) "
                        "VALUES (1000, 'a set', 1, 2)"));
    exec(QStringLiteral("INSERT INTO PlaylistTracks (playlist_id, track_id, position) "
                        "VALUES (1000, %1, 1), (1000, %2, 2), (1000, %3, 3)")
                    .arg(hiddenId.toString(), lostId.toString(), visibleId.toString()));

    QList<RelocatedTrack> relocatedTracks;
    const bool cancel = false;
    ASSERT_TRUE(internalCollection()->getTrackDAO().detectMovedTracks(
            &relocatedTracks, QStringList{movedFile.location()}, &cancel));

    ASSERT_EQ(1, relocatedTracks.size());
    EXPECT_EQ(visibleId, relocatedTracks.first().updatedTrackRef().getId());
    EXPECT_EQ(movedId, relocatedTracks.first().deletedTrackId());
    EXPECT_QSTRING_EQ(movedFile.location(), locationOf(visibleId));
    EXPECT_QSTRING_EQ(hiddenFile.location(), locationOf(hiddenId));
    EXPECT_QSTRING_EQ(lostFile.location(), locationOf(lostId));
    // All are still in the play history, with their tracks.
    EXPECT_QSTRING_EQ("3",
            exec(QStringLiteral("SELECT count(*) FROM PlaylistTracks "
                                "INNER JOIN library ON library.id=PlaylistTracks.track_id "
                                "WHERE playlist_id=1000")));

    // Without a visible one a hidden track is still followed, and stays hidden.
    exec(QStringLiteral("DELETE FROM library WHERE id=%1").arg(lostId.toString()));
    const mixxx::FileInfo hiddenMoved(QDir(tempPath + QStringLiteral("/other")), filename);
    add(hiddenMoved, 199.6);
    relocatedTracks.clear();
    ASSERT_TRUE(internalCollection()->getTrackDAO().detectMovedTracks(
            &relocatedTracks, QStringList{hiddenMoved.location()}, &cancel));
    ASSERT_EQ(1, relocatedTracks.size());
    EXPECT_EQ(hiddenId, relocatedTracks.first().updatedTrackRef().getId());
    EXPECT_QSTRING_EQ("1",
            exec(QStringLiteral("SELECT mixxx_deleted FROM library WHERE id=%1")
                            .arg(hiddenId.toString())));
}

// Regression test for the bug where a BPM-locked track without a beatgrid
// loses its lock when reloaded from the database.
// https://github.com/mixxxdj/mixxx/issues/15196
TEST_F(TrackDAOTest, bpmLockPreservedForTrackWithoutBeats) {
    const mixxx::FileInfo fileInfo(
            QDir(QDir::tempPath()), QStringLiteral("bpmlocked-no-beats.mp3"));
    TrackPointer pTrack = Track::newTemporary(mixxx::FileAccess(fileInfo));
    pTrack->setDuration(135);
    // Lock the BPM although the track has no beatgrid at all.
    pTrack->setBpmLocked(true);
    ASSERT_FALSE(pTrack->getBeats());
    ASSERT_TRUE(pTrack->isBpmLocked());

    const TrackId trackId = internalCollection()->addTrack(pTrack, false);
    ASSERT_TRUE(trackId.isValid());

    // Dropping the last reference evicts the track from the cache
    // synchronously (eviction runs as a direct call on this thread), so the
    // lookup below reloads it from the database instead of returning the
    // cached in-memory object whose lock flag was never lost.
    pTrack.reset();
    ASSERT_TRUE(GlobalTrackCacheLocker().isEmpty());

    const TrackPointer pReloaded = internalCollection()->getTrackById(trackId);
    ASSERT_TRUE(pReloaded);
    EXPECT_FALSE(pReloaded->getBeats());
    EXPECT_TRUE(pReloaded->isBpmLocked());
}

TEST_F(TrackDAOTest, markTrackLocationsAsVerifiedRecoversPresentFilesOnly) {
    // Regression cover for both directions of mixxxdj/mixxx#13533:
    //   1. A track erroneously flagged fs_deleted=1 must be revived when the
    //      file is still present in an unchanged-hash directory (the original
    //      bug).
    //   2. A track legitimately flagged fs_deleted=1 because the file was
    //      removed before the saved directory hash was last updated must NOT
    //      be revived on a subsequent unchanged-hash rescan.
    //
    // markTrackLocationsAsVerified is the cleanup-phase entry point that the
    // scanner uses for every verified location, including those collected
    // from unchanged-hash directories. It should clear fs_deleted /
    // needs_verification for exactly the locations passed in, and leave
    // unrelated rows untouched.
    TrackDAO& trackDAO = internalCollection()->getTrackDAO();

    QDir dir(QDir::tempPath() + QStringLiteral("/verified_dir"));
    mixxx::FileInfo presentFile(dir, QStringLiteral("present.mp3"));
    mixxx::FileInfo deletedFile(dir, QStringLiteral("deleted.mp3"));

    TrackPointer pPresent = Track::newTemporary(mixxx::FileAccess(presentFile));
    TrackPointer pDeleted = Track::newTemporary(mixxx::FileAccess(deletedFile));
    pPresent->setDuration(180);
    pDeleted->setDuration(180);

    TrackId presentId = internalCollection()->addTrack(pPresent, false);
    TrackId deletedId = internalCollection()->addTrack(pDeleted, false);
    ASSERT_TRUE(presentId.isValid());
    ASSERT_TRUE(deletedId.isValid());

    // Both rows simulate the post-`invalidateTrackLocationsInLibrary` state at
    // the start of a scan. The "deleted" row additionally carries the
    // fs_deleted=1 that the previous scan's verifyRemainingTracks set when
    // the file disappeared from disk between scans.
    QSqlQuery setQuery(dbConnection());
    setQuery.prepare(
            "UPDATE track_locations "
            "SET fs_deleted=:fs_deleted, needs_verification=1 "
            "WHERE location=:location");
    setQuery.bindValue(":fs_deleted", 1);
    setQuery.bindValue(":location", presentFile.location());
    ASSERT_TRUE(setQuery.exec());
    setQuery.bindValue(":fs_deleted", 1);
    setQuery.bindValue(":location", deletedFile.location());
    ASSERT_TRUE(setQuery.exec());

    // The recursive scanner only feeds locations whose file is currently
    // present in the directory into markTrackLocationsAsVerified. Simulate
    // that for a delete-then-rescan: only `presentFile` is in the list.
    trackDAO.markTrackLocationsAsVerified(QStringList{presentFile.location()});

    QSqlQuery readQuery(dbConnection());
    readQuery.prepare(
            "SELECT fs_deleted, needs_verification FROM track_locations "
            "WHERE location=:location");

    readQuery.bindValue(":location", presentFile.location());
    ASSERT_TRUE(readQuery.exec());
    ASSERT_TRUE(readQuery.next());
    EXPECT_EQ(0, readQuery.value(0).toInt())
            << "fs_deleted should be cleared for a still-present file";
    EXPECT_EQ(0, readQuery.value(1).toInt())
            << "needs_verification should be cleared for a still-present file";

    readQuery.bindValue(":location", deletedFile.location());
    ASSERT_TRUE(readQuery.exec());
    ASSERT_TRUE(readQuery.next());
    EXPECT_EQ(1, readQuery.value(0).toInt())
            << "fs_deleted must be preserved for a file no longer in the directory";
    EXPECT_EQ(1, readQuery.value(1).toInt())
            << "needs_verification must remain set so verifyRemainingTracks can confirm deletion";
}
