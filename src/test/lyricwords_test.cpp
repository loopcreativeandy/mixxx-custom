// Andy, 2026-12-29: "I would love to have a feature where the lyrics are actually written
// next to the waveform like Virtual DJ does it." = every word where it is sung, cut off
// where the next one begins, the sung one lit; also for stems.
// Songs and lyrics here are invented.
#include <gtest/gtest.h>

#include <QDir>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>

#include "library/lyrics/lyricwordsloader.h"
#include "library/stempairfollower.h"
#include "test/librarytest.h"
#include "track/track.h"
#include "waveform/renderers/lyricsstrip.h"
#include "waveform/renderers/waveformmark.h"

namespace {

const QString kWords = QStringLiteral(
        R"([[10.0,10.4,0,"Paper"],[10.5,11.0,0,"boats"],[14.0,14.3,1,"drift"]])");

LyricWordsPointer words(const QString& json = kWords) {
    return LyricWordsLoader::parse(json.toUtf8(), 0.0, false);
}

class LyricWordsTest : public LibraryTest {
  protected:
    QString filePath() const {
        return QDir(m_dir.path()).filePath(QStringLiteral("lyrics.sqlite"));
    }

    /// The layout music-tools/lyrics/export_sqlite.py makes.
    void writeFile(const QString& relPath, bool withTable = true) {
        const QString connection = QStringLiteral("lyricwords-test");
        {
            QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connection);
            db.setDatabaseName(filePath());
            ASSERT_TRUE(db.open());
            QSqlQuery query(db);
            ASSERT_TRUE(query.exec(QStringLiteral(
                    "CREATE TABLE tracks(rel_path TEXT PRIMARY KEY, artist TEXT, "
                    "title TEXT, src TEXT, lyrics TEXT)")));
            if (withTable) {
                ASSERT_TRUE(query.exec(QStringLiteral(
                        "CREATE TABLE word_times(rel_path TEXT PRIMARY KEY, quality TEXT, "
                        "heard INTEGER, start_shift REAL, stem_delta REAL, words TEXT)")));
                query.prepare(QStringLiteral(
                        "INSERT INTO word_times VALUES(?, 'words', 1, 0.025, 0.048, ?)"));
                query.addBindValue(relPath);
                query.addBindValue(kWords);
                ASSERT_TRUE(query.exec());
            }
        }
        QSqlDatabase::removeDatabase(connection);
    }

    double firstStart(const LyricWordsLoader::Source& source) const {
        const LyricWordsPointer pWords = LyricWordsLoader::read(filePath(), source);
        return pWords ? pWords->words.front().startSeconds : -1.0;
    }

    /// A library row, enough for the pair lookup.
    TrackPointer addSong(int id, const QString& location) {
        QSqlQuery query(internalCollection()->database());
        query.prepare(QStringLiteral(
                "INSERT INTO track_locations (id, location, filename, directory, "
                "filesize, fs_deleted, needs_verification) VALUES (?, ?, ?, '/m', 1, 0, 0)"));
        query.addBindValue(id);
        query.addBindValue(location);
        query.addBindValue(location.section(QChar('/'), -1));
        EXPECT_TRUE(query.exec());
        query.prepare(QStringLiteral(
                "INSERT INTO library (id, artist, title, location, mixxx_deleted) "
                "VALUES (?, 'Some Artist', 'Paper Boats', ?, 0)"));
        query.addBindValue(id);
        query.addBindValue(id);
        EXPECT_TRUE(query.exec());
        return trackCollectionManager()->getTrackById(TrackId(QVariant(id)));
    }

    QTemporaryDir m_dir;
};

TEST_F(LyricWordsTest, SongGetsItsWordsAlsoWithWindowsPaths) {
    writeFile(QStringLiteral("2025/Some Artist - Paper Boats.mp3"));
    // Mixxx counts from the start of the MP3 lead-in: 25 ms later than the box.
    EXPECT_NEAR(10.025,
            firstStart({QStringLiteral("D:\\Music\\2025\\some artist - Paper Boats.mp3"), {}}),
            1e-9);
    // Moved to another folder: still known by its name.
    EXPECT_NEAR(10.025,
            firstStart({QStringLiteral("/m/2026/Some Artist - Paper Boats.mp3"), {}}),
            1e-9);
    EXPECT_EQ(-1.0, firstStart({QStringLiteral("/m/2025/Other - Song.mp3"), {}}));
    EXPECT_TRUE(LyricWordsLoader::read(
            filePath(), {QStringLiteral("/m/2025/Some Artist - Paper Boats.mp3"), {}})
                        ->heard);
}

TEST_F(LyricWordsTest, StemShowsTheWordsOfItsOriginalAtItsOwnTime) {
    writeFile(QStringLiteral("2025/Some Artist - Paper Boats.mp3"));
    const TrackPointer pOriginal =
            addSong(1, QStringLiteral("/m/2025/Some Artist - Paper Boats.mp3"));
    const TrackPointer pStem =
            addSong(2, QStringLiteral("/m/stems/X/Some Artist - Paper Boats.stem.m4a"));
    ASSERT_TRUE(pOriginal && pStem);
    const LyricWordsLoader loader(config(), trackCollectionManager());

    // Not measured by Mixxx yet: what the box measured.
    EXPECT_NEAR(10.048, firstStart(loader.sourceFor(*pStem)), 1e-9);

    // Measured: that delay counts.
    const auto db = internalCollection()->database();
    ASSERT_TRUE(mixxx::stempair::ensureOffsetTable(db));
    ASSERT_TRUE(mixxx::stempair::storeOffset(
            db, pStem->getId(), pOriginal->getId(), 0.071, 0.99));
    EXPECT_NEAR(10.096, firstStart(loader.sourceFor(*pStem)), 1e-9);
}

TEST_F(LyricWordsTest, OldOrBrokenFileMeansNoWords) {
    writeFile(QString(), false);
    EXPECT_EQ(-1.0, firstStart({QStringLiteral("/m/a.mp3"), {}}));
    EXPECT_EQ(nullptr, LyricWordsLoader::read(QStringLiteral("/nowhere/lyrics.sqlite"), {}));
    EXPECT_EQ(nullptr, words(QStringLiteral("[[1.0")));
    EXPECT_EQ(nullptr, words(QStringLiteral("[]")));
    // One bad row doesn't cost the song.
    EXPECT_EQ(1u, words(QStringLiteral(R"([[1,2],7,["x"],[3,2,0,"b"],[4,5,0,"ok"]])"))->words.size());
}

class LyricsStripTest : public testing::Test {
  protected:
    static lyricsstrip::Layout at(double pixelsPerSecond,
            double firstSecond = 9.0,
            float textWidth = 50.f,
            float length = 1000.f) {
        return lyricsstrip::layout(
                words()->words,
                firstSecond,
                length,
                [=](double s) { return static_cast<float>((s - firstSecond) * pixelsPerSecond); },
                [=](int) { return textWidth; });
    }
};

TEST_F(LyricsStripTest, EveryWordStandsWhereItIsSung) {
    const auto layout = at(150);
    ASSERT_EQ(3u, layout.items.size());
    EXPECT_FLOAT_EQ(150.f, layout.items[0].x);
    EXPECT_FLOAT_EQ(225.f, layout.items[1].x);
    EXPECT_FLOAT_EQ(750.f, layout.items[2].x);
    EXPECT_FLOAT_EQ(50.f, layout.items[0].width);
    // One band per phrase, the pause between them is a gap.
    ASSERT_EQ(2u, layout.bands.size());
    EXPECT_LT(layout.bands[0].right, 320.f);
    EXPECT_GT(layout.bands[1].left, 740.f);
}

TEST_F(LyricsStripTest, TooLittleRoomCutsAWordOffBeforeTheNextOne) {
    const auto layout = at(60); // half a second = 30 px, the text needs 50
    ASSERT_EQ(3u, layout.items.size());
    EXPECT_LT(layout.items[0].x + layout.items[0].width, layout.items[1].x);
    EXPECT_FLOAT_EQ(50.f, layout.items[1].width); // the pause after it has room
    // Zoomed far out: bands never lie on top of each other, no scraps of letters.
    const auto zoomedOut = at(4);
    EXPECT_LT(zoomedOut.bands[0].right, zoomedOut.bands[1].left);
    for (const auto& item : zoomedOut.items) {
        EXPECT_GE(item.width, 4.f);
    }
}

TEST_F(LyricsStripTest, ARunningPhraseStaysUntilItHasLeftTheScreen) {
    // The left edge is in the middle of "boats".
    const auto layout = at(150, 10.7);
    ASSERT_EQ(2u, layout.items.size());
    EXPECT_EQ(1, layout.items[0].word);
    EXPECT_LT(layout.items[0].x, 0.f);
    EXPECT_LT(layout.bands[0].left, 0.f);
    EXPECT_EQ(2u, layout.bands.size());
    // Far behind the last word nothing is left.
    EXPECT_TRUE(at(150, 60.0).items.empty());
    EXPECT_TRUE(at(150, 60.0).bands.empty());
}

TEST_F(LyricsStripTest, OnlyTheSungWordIsLit) {
    const auto pWords = words();
    EXPECT_EQ(-1, lyricsstrip::wordAt(pWords->words, 9.9));
    EXPECT_EQ(0, lyricsstrip::wordAt(pWords->words, 10.0));
    EXPECT_EQ(0, lyricsstrip::wordAt(pWords->words, 10.45));
    EXPECT_EQ(1, lyricsstrip::wordAt(pWords->words, 10.5));
    EXPECT_EQ(-1, lyricsstrip::wordAt(pWords->words, 12.0));
}

TEST_F(LyricsStripTest, ALowWaveformGetsSmallerTextOrNone) {
    EXPECT_EQ(16, lyricsstrip::textSize(120.f, 16));
    EXPECT_EQ(10, lyricsstrip::textSize(40.f, 16));
    EXPECT_EQ(0, lyricsstrip::textSize(20.f, 16));
    EXPECT_FLOAT_EQ(0.f, lyricsstrip::height(0));
    EXPECT_FLOAT_EQ(24.f, lyricsstrip::height(16));
}

// Decided 2026-12-29: "Top labels (CUE, loop, intro / outro) move just below the strip while
// lyrics are shown. Hotcue labels stay at the bottom."
TEST_F(LyricsStripTest, LabelsAtTheTopMakeRoom) {
    const auto labelTop = [](const QString& align, float inset) {
        WaveformMark mark(QStringLiteral("[Test]"),
                QString(),
                QString(),
                QStringLiteral("#FFFFFF"),
                align,
                QStringLiteral("CUE"),
                QString(),
                QString(),
                QColor(Qt::red),
                0);
        mark.setBreadth(120.f);
        mark.setTopInset(inset);
        mark.generateImage(1.f);
        return mark.m_label.area().top();
    };
    EXPECT_NEAR(24.0,
            labelTop(QStringLiteral("top|right"), 24.f) -
                    labelTop(QStringLiteral("top|right"), 0.f),
            1e-3);
    EXPECT_EQ(labelTop(QStringLiteral("bottom|right"), 0.f),
            labelTop(QStringLiteral("bottom|right"), 24.f));
}

} // namespace
