#include <gtest/gtest.h>

#include <QDir>
#include <QSqlError>
#include <QSqlQuery>

#include "library/crowdrating/crowdratingstore.h"
#include "test/librarytest.h"
#include "track/track.h"

namespace cr = mixxx::crowdrating;

// andy-custom CP223: a stem file and its original are one song, their crowd
// ratings show on both (waveform overview marks) and survive "Retire Duplicate
// Stems". The deck tint: LibrarySetTest.RatingShowsOnStemAndOriginal.
class CrowdRatingHalvesTest : public LibraryTest {
  protected:
    TrackPointer addTrack(const QString& fileName) {
        const QString directory = QDir::tempPath();
        QSqlQuery location(dbConnection());
        location.prepare(QStringLiteral(
                "INSERT INTO track_locations "
                "(location, filename, directory, filesize, fs_deleted, needs_verification) "
                "VALUES (:location, :filename, :directory, 1, 0, 0)"));
        location.bindValue(":location", QString(directory + QChar('/') + fileName));
        location.bindValue(":filename", fileName);
        location.bindValue(":directory", directory);
        EXPECT_TRUE(location.exec()) << qPrintable(location.lastError().text());
        QSqlQuery library(dbConnection());
        library.prepare(QStringLiteral(
                "INSERT INTO library (title, location, duration, mixxx_deleted) "
                "VALUES (:title, :location, 180, 0)"));
        library.bindValue(":title", fileName);
        library.bindValue(":location", location.lastInsertId());
        EXPECT_TRUE(library.exec()) << qPrintable(library.lastError().text());
        return Track::newDummy(
                directory + QChar('/') + fileName, TrackId(library.lastInsertId()));
    }
};

TEST_F(CrowdRatingHalvesTest, MarksOfBothHalvesInOrder) {
    const TrackPointer pOriginal = addTrack(QStringLiteral("Artist - Song.mp3"));
    const TrackPointer pStem = addTrack(QStringLiteral("Artist - Song.stem.m4a"));
    const TrackPointer pOther = addTrack(QStringLiteral("Artist - Other.mp3"));
    cr::Store store(dbConnection());
    EXPECT_EQ(pStem->getId(), store.otherHalf(*pOriginal));
    EXPECT_EQ(pOriginal->getId(), store.otherHalf(*pStem));
    EXPECT_FALSE(store.otherHalf(*pOther).isValid());

    const QDateTime t = QDateTime::currentDateTime();
    store.add(pStem->getId(), 30, cr::Level::Plus, "Harbour", "Zouk", t.addSecs(60));
    store.add(pOriginal->getId(), 10, cr::Level::Minus, "Harbour", "Zouk", t);
    for (const auto& [track, other] : {std::pair(pOriginal, pStem), std::pair(pStem, pOriginal)}) {
        const auto marks = store.songMarks(track->getId(), other->getId());
        ASSERT_EQ(2, marks.size());
        EXPECT_EQ(cr::Level::Minus, marks[0].level);
        EXPECT_EQ(cr::Level::Plus, marks[1].level);
    }
    EXPECT_EQ(1, store.songMarks(pStem->getId(), TrackId()).size());
}

TEST_F(CrowdRatingHalvesTest, RetiredStemHandsItsRatingsOver) {
    const TrackId oldStem(QVariant(101));
    const TrackId newStem(QVariant(102));
    cr::Store store(dbConnection());
    const QDateTime t = QDateTime::currentDateTime();
    store.add(oldStem, 30, cr::Level::Plus, "Harbour", "Zouk", t);
    store.add(oldStem, -1, cr::Level::Neutral, "Harbour", "Zouk", t.addSecs(1));
    store.add(newStem, 50, cr::Level::PlusPlus, "Harbour", "Zouk", t.addSecs(2));
    EXPECT_EQ(2, store.moveAll(oldStem, newStem));
    EXPECT_TRUE(store.marks(oldStem).isEmpty());
    const auto marks = store.marks(newStem);
    ASSERT_EQ(3, marks.size());
    EXPECT_EQ(30.0, marks[0].posS);
    EXPECT_EQ(cr::Level::PlusPlus, marks[2].level);
    EXPECT_EQ(0, store.moveAll(oldStem, newStem));
}
