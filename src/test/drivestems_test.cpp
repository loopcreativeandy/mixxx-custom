#include "library/drivestems.h"

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QSqlError>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <functional>

#include "library/basetrackcache.h"
#include "library/dao/trackschema.h"
#include "library/externaldrive.h"
#include "library/library_decl.h"
#include "library/missing_hidden/missingtablemodel.h"
#include "library/playlisttablemodel.h"
#include "library/scanner/libraryscanner.h"
#include "library/trackset/crate/crate.h"
#include "library/trackset/crate/cratetablemodel.h"
#include "test/librarytest.h"
#include "test/playerinfofortest.h"
#include "track/track.h"

using namespace mixxx::drivestems;

// ANDY'S WISH (2026-12-09): an external drive with more stems, built like the music
// folder. Unplugged, the stems that are only there disappear from the library and
// come back with all their hotcues, grids and BPM. Never a second track for one
// stem, the file on the laptop wins, and copying or moving a stem between laptop
// and drive keeps everything.
class DriveStemsTest : public LibraryTest {
  protected:
    void SetUp() override {
        ASSERT_TRUE(m_dir.isValid());
        makeDir(QStringLiteral("laptop/homeMusic/stems"));
        makeDir(QStringLiteral("laptop/oldStems"));
        makeDir(QStringLiteral("E/homeMusic/stems"));
        m_musicPath = m_dir.filePath(QStringLiteral("E"));
        m_musicDirs = QStringList{m_dir.filePath(QStringLiteral("laptop/homeMusic")),
                m_dir.filePath(QStringLiteral("laptop/oldStems"))};
    }

    QString makeDir(const QString& relative) {
        EXPECT_TRUE(QDir(m_dir.path()).mkpath(relative));
        return m_dir.filePath(relative);
    }

    QString onLaptop(const QString& name) const {
        return m_dir.filePath(QStringLiteral("laptop/homeMusic/stems/") + name);
    }

    QString onDrive(const QString& name) const {
        return m_musicPath + QStringLiteral("/homeMusic/stems/") + name;
    }

    static void writeFile(const QString& path, const QByteArray& content = "stem") {
        QFile file(path);
        ASSERT_TRUE(file.open(QIODevice::WriteOnly)) << qPrintable(path);
        file.write(content);
    }

    bool sql(const QString& statement) const {
        QSqlQuery query(dbConnection());
        const bool ok = query.exec(statement);
        EXPECT_TRUE(ok) << qPrintable(query.lastError().text());
        return ok;
    }

    QVariant value(const QString& statement) const {
        QSqlQuery query(dbConnection());
        EXPECT_TRUE(query.exec(statement)) << qPrintable(query.lastError().text());
        return query.next() ? query.value(0) : QVariant();
    }

    TrackId addTrack(const QString& path, qint64 size = 4) {
        QSqlQuery query(dbConnection());
        query.prepare(QStringLiteral(
                "INSERT INTO track_locations (location, directory, filename, filesize, "
                "fs_deleted, needs_verification) VALUES (?, ?, ?, ?, 0, 0)"));
        query.addBindValue(path);
        query.addBindValue(QFileInfo(path).path());
        query.addBindValue(QFileInfo(path).fileName());
        query.addBindValue(size);
        EXPECT_TRUE(query.exec());
        const QVariant locationId = query.lastInsertId();
        query.prepare(QStringLiteral(
                "INSERT INTO library (location, mixxx_deleted, title) VALUES (?, 0, 'x')"));
        query.addBindValue(locationId);
        EXPECT_TRUE(query.exec());
        return TrackId(query.lastInsertId());
    }

    void addHotcue(TrackId id) {
        sql(QStringLiteral("INSERT INTO cues (track_id, type, position, hotcue) "
                           "VALUES (%1, 1, 1000, 0)")
                        .arg(id.toString()));
    }

    int hotcuesOf(TrackId id) const {
        return value(QStringLiteral(
                "SELECT COUNT(*) FROM cues WHERE hotcue >= 0 AND track_id = %1")
                        .arg(id.toString()))
                .toInt();
    }

    QString locationOf(TrackId id) const {
        return value(QStringLiteral(
                "SELECT track_locations.location FROM library JOIN track_locations "
                "ON track_locations.id = library.location WHERE library.id = %1")
                        .arg(id.toString()))
                .toString();
    }

    bool isVisible(TrackId id) const {
        return value(QStringLiteral(
                "SELECT COUNT(*) FROM library JOIN track_locations "
                "ON track_locations.id = library.location "
                "WHERE fs_deleted = 0 AND mixxx_deleted = 0 AND library.id = %1")
                       .arg(id.toString()))
                       .toInt() == 1;
    }

    int numTracks() const {
        return value(QStringLiteral("SELECT COUNT(*) FROM library")).toInt();
    }

    Changes withDrive() const {
        return resolve(dbConnection(), readDrive(m_musicDirs, m_musicPath));
    }

    /// The way the scanner does it, the copies on the drive follow the laptop first.
    Changes plugIn(FollowedMoves* pMoves = nullptr) const {
        Drive drive = readDrive(m_musicDirs, m_musicPath);
        const FollowedMoves moves = followMovesOnLaptop(dbConnection(), &drive);
        if (pMoves) {
            *pMoves = moves;
        }
        return resolve(dbConnection(), drive);
    }

    Changes withoutDrive() const {
        return resolve(dbConnection(), Drive{});
    }

    PlayerInfoForTest m_playerInfo; // the table models ask it which songs are playing
    QTemporaryDir m_dir;
    QString m_musicPath;
    QStringList m_musicDirs;
};

TEST_F(DriveStemsTest, UnpluggedStemsDisappearAndComeBackWithTheirCues) {
    const QString name = QStringLiteral("Only Drive.stem.mp4");
    writeFile(onDrive(name), "another song");
    writeFile(onLaptop(QStringLiteral("Both.stem.mp4")));
    writeFile(onDrive(QStringLiteral("Both.stem.mp4")));
    const TrackId both = addTrack(onLaptop(QStringLiteral("Both.stem.mp4")));

    Changes changes = withDrive();
    ASSERT_EQ(1, changes.newStems.size()); // "Both" is not a second track
    EXPECT_EQ(onDrive(name), changes.newStems.first().drivePath);
    const TrackId id = addTrack(onDrive(name));
    ASSERT_TRUE(rememberNewStem(dbConnection(), changes.newStems.first()));
    addHotcue(id);
    EXPECT_TRUE(withDrive().isEmpty()); // settled
    EXPECT_TRUE(withDrive().newStems.isEmpty());

    changes = withoutDrive();
    EXPECT_EQ(1, changes.numHidden);
    EXPECT_FALSE(isVisible(id));
    EXPECT_TRUE(isVisible(both));

    // another letter
    const QString newRoot = m_dir.filePath(QStringLiteral("G"));
    ASSERT_TRUE(QDir().rename(m_musicPath, newRoot));
    m_musicPath = newRoot;
    changes = withDrive();
    EXPECT_TRUE(changes.newStems.isEmpty());
    EXPECT_TRUE(isVisible(id));
    EXPECT_EQ(onDrive(name), locationOf(id));
    EXPECT_EQ(1, hotcuesOf(id));
    EXPECT_EQ(onLaptop(QStringLiteral("Both.stem.mp4")), locationOf(both));
    EXPECT_EQ(2, numTracks());
}

TEST_F(DriveStemsTest, MovedToTheDriveAndCopiedBackStaysTheSameTrack) {
    const QString name = QStringLiteral("Song.stem.mp4");
    writeFile(onLaptop(name));
    writeFile(onDrive(name));
    const TrackId id = addTrack(onLaptop(name));
    addHotcue(id);
    EXPECT_TRUE(withDrive().isEmpty());

    ASSERT_TRUE(QFile::remove(onLaptop(name)));
    Changes changes = withDrive();
    ASSERT_EQ(1, changes.relocated.size());
    EXPECT_EQ(id, changes.relocated.first().updatedTrackRef().getId());
    EXPECT_EQ(onDrive(name), locationOf(id));
    EXPECT_TRUE(isVisible(id));
    EXPECT_TRUE(changes.newStems.isEmpty());

    // copied back, even if the drive is not plugged in when Mixxx looks
    withoutDrive();
    EXPECT_FALSE(isVisible(id));
    writeFile(onLaptop(name));
    withoutDrive();
    EXPECT_EQ(onLaptop(name), locationOf(id));
    EXPECT_TRUE(isVisible(id));
    EXPECT_EQ(1, hotcuesOf(id));
    EXPECT_EQ(1, numTracks());
}

// A normal lost file on the laptop has nothing to do with the drive.
TEST_F(DriveStemsTest, OtherTracksAreLeftAlone) {
    const TrackId lostStem = addTrack(onLaptop(QStringLiteral("Lost.stem.mp4")));
    const TrackId song = addTrack(m_dir.filePath(QStringLiteral("laptop/homeMusic/a.mp3")));
    writeFile(m_musicPath + QStringLiteral("/homeMusic/a.mp3"));
    writeFile(m_musicPath + QStringLiteral("/homeMusic/b.mp3"));
    writeFile(onDrive(QStringLiteral("._Song.stem.mp4")));
    const Changes changes = withDrive();
    EXPECT_TRUE(changes.isEmpty());
    EXPECT_TRUE(changes.newStems.isEmpty());
    EXPECT_TRUE(withoutDrive().isEmpty());
    EXPECT_TRUE(isVisible(lostStem)); // the scanner decides about it
    EXPECT_TRUE(isVisible(song));
}

TEST_F(DriveStemsTest, TwoTracksForOneStemBecomeOneAndKeepTheCues) {
    const QString name = QStringLiteral("Song.stem.mp4");
    writeFile(onDrive(name));
    const TrackId old = addTrack(onDrive(name));
    addHotcue(old);
    withDrive();
    // copied to the laptop, official Mixxx has added it there as a new song
    writeFile(onLaptop(name));
    const TrackId second = addTrack(onLaptop(name));
    const Changes changes = withDrive();
    ASSERT_EQ(1, changes.relocated.size());
    EXPECT_EQ(second, changes.relocated.first().deletedTrackId());
    EXPECT_EQ(1, numTracks());
    EXPECT_EQ(onLaptop(name), locationOf(old));
    EXPECT_EQ(1, hotcuesOf(old));
    EXPECT_TRUE(isVisible(old));
}

TEST_F(DriveStemsTest, TwoTracksWithCuesAreBothKeptAndOnlyOneIsShown) {
    const QString name = QStringLiteral("Song.stem.mp4");
    writeFile(onDrive(name));
    const TrackId old = addTrack(onDrive(name));
    addHotcue(old);
    withDrive();
    writeFile(onLaptop(name));
    const TrackId second = addTrack(onLaptop(name));
    addHotcue(second);
    withDrive();
    EXPECT_EQ(2, numTracks());
    EXPECT_FALSE(isVisible(old));
    EXPECT_TRUE(isVisible(second));
    EXPECT_EQ(1, hotcuesOf(old));
    EXPECT_TRUE(withDrive().isEmpty()); // and it stays that way
}

// The one on a deck is not taken away from under his hands.
TEST_F(DriveStemsTest, ALoadedTrackIsNeverMergedAway) {
    const QString name = QStringLiteral("Song.stem.mp4");
    writeFile(onDrive(name));
    const TrackId old = addTrack(onDrive(name));
    addHotcue(old);
    withDrive();
    writeFile(onLaptop(name));
    const TrackId loaded = addTrack(onLaptop(name));
    resolve(dbConnection(), readDrive(m_musicDirs, m_musicPath), {loaded});
    EXPECT_EQ(2, numTracks());
    EXPECT_TRUE(isVisible(loaded));
    withDrive(); // unloaded
    EXPECT_EQ(1, numTracks());
    EXPECT_TRUE(isVisible(old));
}

TEST_F(DriveStemsTest, TidyingUpOnTheDriveKeepsTheTrack) {
    writeFile(onDrive(QStringLiteral("Song.stem.mp4")));
    const TrackId id = addTrack(onDrive(QStringLiteral("Song.stem.mp4")));
    withDrive();
    makeDir(QStringLiteral("E/homeMusic/stems/2026"));
    const QString newPath = onDrive(QStringLiteral("2026/Song.stem.mp4"));
    ASSERT_TRUE(QFile::rename(onDrive(QStringLiteral("Song.stem.mp4")), newPath));
    const Changes changes = withDrive();
    EXPECT_TRUE(changes.newStems.isEmpty());
    EXPECT_EQ(newPath, locationOf(id));
    EXPECT_TRUE(isVisible(id));
}

// ANDY'S WISH (2026-12-30: "yes, I would say yes"): a stem that is on the laptop and on the
// drive, moved on the laptop: the copy on the drive moves along, no second track.
TEST_F(DriveStemsTest, CopyOnTheDriveMovesLikeTheStemOnTheLaptop) {
    const QString name = QStringLiteral("Song.stem.mp4");
    writeFile(onLaptop(name));
    writeFile(onDrive(name));
    writeFile(onDrive(QStringLiteral("Only Drive.stem.mp4")), "another song");
    // Ctrl+B has moved it, file and track. The drive wasn't plugged in.
    makeDir(QStringLiteral("laptop/homeMusic/stems/NUO"));
    const QString moved = QStringLiteral("NUO/Song.stem.mp4");
    ASSERT_TRUE(QFile::rename(onLaptop(name), onLaptop(moved)));
    const TrackId id = addTrack(onLaptop(moved));
    addHotcue(id);

    FollowedMoves moves;
    Changes changes = plugIn(&moves);
    EXPECT_EQ(1, moves.numMoved);
    EXPECT_EQ(0, moves.numFailed);
    EXPECT_FALSE(QFile::exists(onDrive(name)));
    EXPECT_TRUE(QFile::exists(onDrive(moved)));
    EXPECT_EQ(onLaptop(moved), locationOf(id));
    ASSERT_EQ(1, changes.newStems.size()); // only the one that really is new
    EXPECT_EQ(onDrive(QStringLiteral("Only Drive.stem.mp4")),
            changes.newStems.first().drivePath);
    plugIn(&moves);
    EXPECT_EQ(0, moves.numMoved); // settled

    // It is the backup copy: gone from the laptop, the same track plays it.
    ASSERT_TRUE(QFile::remove(onLaptop(moved)));
    plugIn(&moves);
    EXPECT_EQ(0, moves.numMoved);
    EXPECT_EQ(onDrive(moved), locationOf(id));
    EXPECT_TRUE(isVisible(id));
    EXPECT_EQ(1, hotcuesOf(id));
}

// Moved or renamed by hand, no library scan or Ctrl+B since then: the track still has the
// old place. It must not switch to the drive, the scan would make a second one.
TEST_F(DriveStemsTest, CopyFollowsARenamedStemBeforeTheTrackDoes) {
    writeFile(onLaptop(QStringLiteral("Old.stem.mp4")));
    writeFile(onDrive(QStringLiteral("Old.stem.mp4")));
    const TrackId id = addTrack(onLaptop(QStringLiteral("Old.stem.mp4")));
    ASSERT_TRUE(QFile::rename(onLaptop(QStringLiteral("Old.stem.mp4")),
            onLaptop(QStringLiteral("New.stem.mp4"))));
    FollowedMoves moves;
    const Changes changes = plugIn(&moves);
    EXPECT_EQ(1, moves.numMoved);
    EXPECT_TRUE(QFile::exists(onDrive(QStringLiteral("New.stem.mp4"))));
    EXPECT_TRUE(changes.isEmpty());
    EXPECT_TRUE(changes.newStems.isEmpty());
    EXPECT_EQ(onLaptop(QStringLiteral("Old.stem.mp4")), locationOf(id));
}

// Filled again after the move: the old copy stays on the drive, nothing is overwritten or
// deleted there, but it is no second track.
TEST_F(DriveStemsTest, OldCopyNextToTheNewOneIsLeftAloneAndNotAdded) {
    makeDir(QStringLiteral("laptop/homeMusic/stems/NUO"));
    makeDir(QStringLiteral("E/homeMusic/stems/NUO"));
    const QString name = QStringLiteral("Song.stem.mp4");
    const QString moved = QStringLiteral("NUO/Song.stem.mp4");
    writeFile(onLaptop(moved));
    writeFile(onDrive(moved));
    writeFile(onDrive(name));
    addTrack(onLaptop(moved));
    FollowedMoves moves;
    const Changes changes = plugIn(&moves);
    EXPECT_EQ(0, moves.numMoved);
    EXPECT_TRUE(QFile::exists(onDrive(name)));
    EXPECT_TRUE(QFile::exists(onDrive(moved)));
    EXPECT_TRUE(changes.isEmpty());
    EXPECT_TRUE(changes.newStems.isEmpty());
}

// Same name and size is not enough, and a stem that lives on the drive stays where it is,
// also under another drive letter.
TEST_F(DriveStemsTest, OnlyACopyOfTheMovedStemIsMovedOnTheDrive) {
    makeDir(QStringLiteral("laptop/homeMusic/stems/NUO"));
    const QString name = QStringLiteral("Song.stem.mp4");
    const QString moved = QStringLiteral("NUO/Song.stem.mp4");
    // As big as real ones: only pieces of them are compared.
    QByteArray content(1000 * 1000, 'a');
    writeFile(onLaptop(moved), content);
    addTrack(onLaptop(moved));
    content[content.size() / 2 + 100] = 'b';
    writeFile(onDrive(name), content);
    FollowedMoves moves;
    Changes changes = plugIn(&moves);
    EXPECT_EQ(0, moves.numMoved);
    ASSERT_EQ(1, changes.newStems.size());
    const TrackId id = addTrack(onDrive(name));
    ASSERT_TRUE(rememberNewStem(dbConnection(), changes.newStems.first()));

    // Now the laptop's is the same, but the one on the drive has its own track.
    writeFile(onLaptop(moved), content);
    const QString newRoot = m_dir.filePath(QStringLiteral("G"));
    ASSERT_TRUE(QDir().rename(m_musicPath, newRoot));
    m_musicPath = newRoot;
    changes = plugIn(&moves);
    EXPECT_EQ(0, moves.numMoved);
    EXPECT_EQ(onDrive(name), locationOf(id));
    EXPECT_TRUE(isVisible(id));

    // And two copies on the laptop under other names: no guessing.
    writeFile(onDrive(QStringLiteral("Twice.stem.mp4")), "twice");
    writeFile(onLaptop(QStringLiteral("One.stem.mp4")), "twice");
    writeFile(onLaptop(QStringLiteral("Two.stem.mp4")), "twice");
    changes = plugIn(&moves);
    EXPECT_EQ(0, moves.numMoved);
    EXPECT_TRUE(QFile::exists(onDrive(QStringLiteral("Twice.stem.mp4"))));
    EXPECT_TRUE(changes.newStems.isEmpty());
}

#ifndef Q_OS_WIN // folder permissions work differently there
TEST_F(DriveStemsTest, CopyOnAWriteProtectedDriveIsNoSecondTrack) {
    makeDir(QStringLiteral("laptop/homeMusic/stems/NUO"));
    const QString name = QStringLiteral("Song.stem.mp4");
    const QString moved = QStringLiteral("NUO/Song.stem.mp4");
    writeFile(onLaptop(moved));
    addTrack(onLaptop(moved));
    writeFile(onDrive(name));
    const QString folder = QFileInfo(onDrive(name)).path();
    ASSERT_TRUE(QFile::setPermissions(folder, QFile::ReadOwner | QFile::ExeOwner));
    FollowedMoves moves;
    const Changes changes = plugIn(&moves);
    QFile::setPermissions(folder, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    EXPECT_EQ(1, moves.numFailed);
    EXPECT_TRUE(QFile::exists(onDrive(name)));
    EXPECT_TRUE(changes.newStems.isEmpty());
    plugIn(&moves); // next time
    EXPECT_EQ(1, moves.numMoved);
}
#endif

TEST_F(DriveStemsTest, PlaylistsCratesAndMissingTracksDontShowHiddenStems) {
    const QString name = QStringLiteral("Song.stem.mp4");
    writeFile(onDrive(name));
    const TrackId id = addTrack(onDrive(name));
    withDrive();
    auto& playlists = internalCollection()->getPlaylistDAO();
    const int playlist = playlists.createPlaylist(QStringLiteral("P"));
    const int history = playlists.createPlaylist(
            QStringLiteral("H"), PlaylistDAO::PLHT_SET_LOG);
    ASSERT_TRUE(playlists.appendTrackToPlaylist(id, playlist));
    ASSERT_TRUE(playlists.appendTrackToPlaylist(id, history));
    Crate crate;
    crate.setName(QStringLiteral("C"));
    CrateId crateId;
    ASSERT_TRUE(internalCollection()->insertCrate(crate, &crateId));
    ASSERT_TRUE(internalCollection()->addCrateTracks(crateId, {id}));

    internalCollection()->connectTrackSource(QSharedPointer<BaseTrackCache>::create(
            internalCollection(),
            QStringLiteral("library"),
            LIBRARYTABLE_ID,
            QStringList{LIBRARYTABLE_ID, LIBRARYTABLE_ARTIST, LIBRARYTABLE_TITLE},
            QStringList{LIBRARYTABLE_TITLE},
            true));
    // The models create the views that are counted here.
    PlaylistTableModel playlistModel(nullptr, trackCollectionManager(), "test.playlist");
    playlistModel.selectPlaylist(playlist);
    PlaylistTableModel historyModel(nullptr, trackCollectionManager(), "test.history");
    historyModel.selectPlaylist(history);
    CrateTableModel crateModel(nullptr, trackCollectionManager());
    crateModel.selectCrate(crateId);
    MissingTableModel missingModel(nullptr, trackCollectionManager());
    const auto countIn = [this](const QString& view) {
        return value(QStringLiteral("SELECT COUNT(*) FROM ") + view).toInt();
    };
    const QString playlistView = QStringLiteral("playlist_%1").arg(playlist);
    const QString historyView = QStringLiteral("playlist_%1").arg(history);
    const QString crateView = QStringLiteral("crate_%1").arg(crateId.toString());
    const QString missingView = QStringLiteral("missing_songs");

    EXPECT_EQ(1, countIn(playlistView));
    EXPECT_EQ(1, countIn(crateView));
    withoutDrive();
    EXPECT_EQ(0, countIn(playlistView));
    EXPECT_EQ(0, countIn(crateView));
    EXPECT_EQ(1, countIn(historyView));
    EXPECT_EQ(0, countIn(missingView));
    withDrive();
    EXPECT_EQ(1, countIn(playlistView));
    EXPECT_EQ(1, countIn(crateView));

    // Deleted on the drive too: that one is really missing.
    ASSERT_TRUE(QFile::remove(onDrive(name)));
    withDrive();
    EXPECT_EQ(1, countIn(missingView));
}

TEST_F(DriveStemsTest, FindsOutWhichFolderTheDriveMirrors) {
    const QString library = m_musicDirs.first();
    const auto pairOf = [this](const QString& folder) {
        const auto pairs = pairFolders(m_musicDirs, makeDir(folder));
        return pairs.size() == 1 ? pairs.first() : FolderPair{};
    };
    EXPECT_EQ(library, pairOf(QStringLiteral("E")).localDir);
    EXPECT_EQ(m_dir.filePath(QStringLiteral("E/homeMusic")),
            pairOf(QStringLiteral("E")).driveDir);
    EXPECT_EQ(library, pairOf(QStringLiteral("F/homeMusic")).localDir);
    EXPECT_EQ(library + QStringLiteral("/stems"), pairOf(QStringLiteral("F/Stems")).localDir);
    makeDir(QStringLiteral("H/Music/stems"));
    EXPECT_EQ(library, pairOf(QStringLiteral("H/Music")).localDir);
    makeDir(QStringLiteral("E/oldStems"));
    EXPECT_EQ(2, pairFolders(m_musicDirs, m_musicPath).size());
    EXPECT_TRUE(pairFolders(m_musicDirs, makeDir(QStringLiteral("I/Photos"))).isEmpty());
}

TEST_F(DriveStemsTest, TheMusicFolderOnTheLaptopCanMove) {
    writeFile(onDrive(QStringLiteral("Song.stem.mp4")));
    const TrackId id = addTrack(onDrive(QStringLiteral("Song.stem.mp4")));
    withDrive();
    const QString newDir = m_dir.filePath(QStringLiteral("laptop/moved/homeMusic"));
    makeDir(QStringLiteral("laptop/moved"));
    ASSERT_TRUE(QDir().rename(m_musicDirs.first(), newDir));
    ASSERT_TRUE(relocateLocalDirectory(dbConnection(), m_musicDirs.first(), newDir));
    m_musicDirs[0] = newDir;
    EXPECT_TRUE(withDrive().newStems.isEmpty());
    EXPECT_TRUE(isVisible(id));
}

// The whole way through the scanner thread, with a real stem file.
TEST_F(DriveStemsTest, ScannerAddsHidesAndSurvivesALibraryScan) {
    const QString name = QStringLiteral("Real.stem.mp4");
    ASSERT_TRUE(QFile::copy(
            getTestDir().filePath(QStringLiteral("stems/sin_AAC_256kbps_VBR.stem.mp4")),
            onDrive(name)));
    for (const QString& dir : std::as_const(m_musicDirs)) {
        ASSERT_EQ(DirectoryDAO::AddResult::Ok,
                trackCollectionManager()->addDirectory(mixxx::FileInfo(dir)));
    }

    LibraryScanner scanner(dbConnectionPooler(), config());
    QList<DriveStemsSummary> summaries;
    bool scanned = false;
    QObject context;
    QObject::connect(&scanner,
            &LibraryScanner::driveStemsUpdated,
            &context,
            [&summaries](const DriveStemsSummary& summary) { summaries.append(summary); });
    QObject::connect(&scanner, &LibraryScanner::scanFinished, &context, [&scanned] {
        scanned = true;
    });
    const auto waitFor = [](const std::function<bool()>& isDone) {
        QElapsedTimer timer;
        timer.start();
        while (!isDone() && timer.elapsed() < 30000) {
            QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents, 50);
        }
        return isDone();
    };
    scanner.start();

    scanner.setExternalDrive(m_musicPath);
    ASSERT_TRUE(waitFor([&summaries] {
        return !summaries.isEmpty() && summaries.constLast().numAdded == 1;
    }));
    const TrackId id(value(QStringLiteral("SELECT id FROM library")));
    ASSERT_TRUE(id.isValid());
    EXPECT_TRUE(isVisible(id));
    EXPECT_EQ(onDrive(name), locationOf(id));

    // Switched off, but still plugged in: a scan must not bring it back.
    summaries.clear();
    scanner.setExternalDrive(QString());
    ASSERT_TRUE(waitFor([&summaries] { return !summaries.isEmpty(); }));
    EXPECT_FALSE(isVisible(id));
    scanner.scan(true);
    ASSERT_TRUE(waitFor([&scanned] { return scanned; }));
    EXPECT_FALSE(isVisible(id));

    // Copied to the laptop: the scan finds the file, no second track.
    ASSERT_TRUE(QFile::copy(onDrive(name), onLaptop(name)));
    scanned = false;
    scanner.scan(true);
    ASSERT_TRUE(waitFor([&scanned] { return scanned; }));
    EXPECT_EQ(1, numTracks());
    EXPECT_EQ(onLaptop(name), locationOf(id));
    EXPECT_TRUE(isVisible(id));

    // CP249: the drive is there, he moves the stem on the laptop and scans.
    summaries.clear();
    scanner.setExternalDrive(m_musicPath);
    ASSERT_TRUE(waitFor([&summaries] { return !summaries.isEmpty(); }));
    makeDir(QStringLiteral("laptop/homeMusic/stems/NUO"));
    const QString moved = QStringLiteral("NUO/Real.stem.mp4");
    ASSERT_TRUE(QFile::rename(onLaptop(name), onLaptop(moved)));
    scanned = false;
    summaries.clear();
    scanner.scan(true);
    ASSERT_TRUE(waitFor([&scanned] { return scanned; }));
    EXPECT_TRUE(QFile::exists(onDrive(moved)));
    EXPECT_FALSE(QFile::exists(onDrive(name)));
    EXPECT_EQ(1, numTracks());
    EXPECT_EQ(onLaptop(moved), locationOf(TrackId(value(QStringLiteral("SELECT id FROM library")))));
    int numMoved = 0;
    for (const DriveStemsSummary& summary : std::as_const(summaries)) {
        numMoved += summary.numMovedOnDrive;
    }
    EXPECT_EQ(1, numMoved);

    // Back again, this time told by Ctrl+B.
    ASSERT_TRUE(QFile::rename(onLaptop(moved), onLaptop(name)));
    ASSERT_TRUE(sql(QStringLiteral("UPDATE track_locations SET location = '%1', "
                                   "directory = '%2' WHERE filename = 'Real.stem.mp4'")
                            .arg(onLaptop(name), QFileInfo(onLaptop(name)).path())));
    summaries.clear();
    scanner.followMovesOnDrive();
    ASSERT_TRUE(waitFor([&summaries] { return !summaries.isEmpty(); }));
    EXPECT_TRUE(QFile::exists(onDrive(name)));
    EXPECT_FALSE(QFile::exists(onDrive(moved)));
    EXPECT_EQ(1, numTracks());
}

// CP237: the box and the BPM / key list know a stem by its place on the laptop,
// wherever its file is.
TEST_F(DriveStemsTest, AStemKeepsItsPlaceOnTheLaptop) {
    const QString name = QStringLiteral("Song.stem.mp4");
    const auto placeOf = [this](TrackId id) {
        return value(QStringLiteral("SELECT ") + laptopPathColumn() +
                QStringLiteral(" FROM library JOIN track_locations "
                               "ON track_locations.id = library.location WHERE library.id = ") +
                id.toString())
                .toString();
    };
    writeFile(onDrive(name));
    const TrackId id = addTrack(onDrive(name));
    const TrackId song = addTrack(m_dir.filePath(QStringLiteral("laptop/homeMusic/a.mp3")));
    withDrive();
    EXPECT_EQ(onLaptop(name), placeOf(id));
    EXPECT_EQ(onLaptop(name), laptopPathOf(dbConnection(), onDrive(name)));
    EXPECT_EQ(locationOf(song), placeOf(song));
    EXPECT_EQ(locationOf(song), laptopPathOf(dbConnection(), locationOf(song)));
    EXPECT_EQ(1, stemsOnlyOnDrive(dbConnection()).size());
    EXPECT_EQ(id, stemsOnlyOnDrive(dbConnection()).value(pathKey(onLaptop(name))));
    withoutDrive();
    EXPECT_EQ(onLaptop(name), placeOf(id));
    EXPECT_EQ(id, stemsOnlyOnDrive(dbConnection()).value(pathKey(onLaptop(name))));

    // Copied to the laptop, and he worked on a second track for it: that one counts.
    writeFile(onLaptop(name));
    addHotcue(id);
    addHotcue(addTrack(onLaptop(name)));
    withDrive();
    EXPECT_EQ(3, numTracks());
    EXPECT_TRUE(stemsOnlyOnDrive(dbConnection()).isEmpty());
}

// ANDY'S WISH (2026-12-09): stems that are only on the drive get a small drive icon.
TEST_F(DriveStemsTest, OnlyStemsOnTheDriveHaveTheDriveIcon) {
    writeFile(onDrive(QStringLiteral("Only.stem.mp4")));
    writeFile(onLaptop(QStringLiteral("Both.stem.mp4")));
    writeFile(onDrive(QStringLiteral("Both.stem.mp4")));
    const TrackId only = addTrack(onDrive(QStringLiteral("Only.stem.mp4")));
    const TrackId both = addTrack(onLaptop(QStringLiteral("Both.stem.mp4")));
    withDrive();
    ASSERT_TRUE(sql(QStringLiteral(
            "CREATE TEMPORARY VIEW drive_icon_test AS SELECT library.id, artist, title, "
            "track_locations.location AS location, fs_deleted "
            "FROM library JOIN track_locations ON track_locations.id = library.location")));
    const QStringList columns{LIBRARYTABLE_ID,
            LIBRARYTABLE_ARTIST,
            LIBRARYTABLE_TITLE,
            QStringLiteral("location"),
            QStringLiteral("fs_deleted")};
    internalCollection()->connectTrackSource(QSharedPointer<BaseTrackCache>::create(
            internalCollection(),
            QStringLiteral("drive_icon_test"),
            LIBRARYTABLE_ID,
            columns,
            QStringList{LIBRARYTABLE_TITLE},
            true));
    auto& playlists = internalCollection()->getPlaylistDAO();
    const int playlist = playlists.createPlaylist(QStringLiteral("P"));
    ASSERT_TRUE(playlists.appendTrackToPlaylist(only, playlist));
    ASSERT_TRUE(playlists.appendTrackToPlaylist(both, playlist));
    PlaylistTableModel model(nullptr, trackCollectionManager(), "test.driveicon");
    model.selectPlaylist(playlist);
    model.select();
    ASSERT_EQ(2, model.rowCount());
    const auto iconOf = [&model](TrackId id, const QString& column) {
        const auto rows = model.getTrackRows(id);
        const QModelIndex index = model.index(rows.value(0), model.fieldIndex(column));
        return model.data(index, Qt::DecorationRole).value<QIcon>();
    };
    EXPECT_TRUE(iconOf(only, LIBRARYTABLE_TITLE).isNull()); // no drive in use
    mixxx::externaldrive::setMusicPathInUse(m_musicPath);
    EXPECT_FALSE(iconOf(only, LIBRARYTABLE_TITLE).pixmap(16, 16).isNull());
    EXPECT_TRUE(iconOf(only, LIBRARYTABLE_ARTIST).isNull());
    EXPECT_TRUE(iconOf(both, LIBRARYTABLE_TITLE).isNull());
    mixxx::externaldrive::setMusicPathInUse(QString());
}
