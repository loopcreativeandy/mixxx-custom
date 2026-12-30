// Andy, 2026-12-29: "a smart playlist for all songs that have lyrics that I can use for
// displaying them with the song, like with a waveform", and "a second smart playlist" for
// "just the ones where the lyrics are like good and not auto-generated".
// Songs and lyrics here are invented.
#include <gtest/gtest.h>

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QTemporaryDir>

#include "library/lyrics/lyricsindex.h"
#include "library/lyrics/lyricwordsloader.h"
#include "library/lyrics/timedlyrics.h"
#include "library/searchqueryparser.h"
#include "library/stemoriginal.h"
#include "library/trackset/smartplaylist/smartplaylistfeature.h"
#include "test/librarytest.h"
#include "track/track.h"

namespace {

using Ids = QList<int>;

struct FileSong {
    QString relPath;
    QString quality;
    bool heard;
    QString words = QStringLiteral(R"([[10.0,10.4,0,"Paper"]])");
};

class TimedLyricsTest : public LibraryTest {
  protected:
    TimedLyricsTest()
            : m_parser(internalCollection(), {QStringLiteral("artist"), QStringLiteral("title")}) {
        config()->setValue(ConfigKey(QStringLiteral("[Lyrics]"), QStringLiteral("index_path")),
                filePath());
    }

    QString filePath() const {
        return QDir(m_dir.path()).filePath(QStringLiteral("lyrics.sqlite"));
    }

    /// The layout music-tools/lyrics/export_sqlite.py makes, swapped in as the box sync does.
    void writeFile(const QList<FileSong>& songs, bool withTable = true) {
        QFile::remove(filePath());
        const QString connection = QStringLiteral("timedlyrics-test");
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
                for (const FileSong& song : songs) {
                    query.prepare(QStringLiteral(
                            "INSERT INTO word_times VALUES(?, ?, ?, 0.025, 0.048, ?)"));
                    query.addBindValue(song.relPath);
                    query.addBindValue(song.quality);
                    query.addBindValue(song.heard ? 1 : 0);
                    query.addBindValue(song.words);
                    ASSERT_TRUE(query.exec());
                }
            }
        }
        QSqlDatabase::removeDatabase(connection);
        // A new file is known by its time or size. Two written within the same millisecond
        // would look the same; the box sync never does that.
        QFile file(filePath());
        ASSERT_TRUE(file.open(QIODevice::ReadWrite));
        m_fileTime = m_fileTime.addSecs(60);
        ASSERT_TRUE(file.setFileTime(m_fileTime, QFileDevice::FileModificationTime));
    }

    void addSong(int id, const QString& location, const QString& artist, const QString& title) {
        QSqlQuery query(internalCollection()->database());
        query.prepare(QStringLiteral(
                "INSERT INTO track_locations (id, location, filename, directory, "
                "filesize, fs_deleted, needs_verification) VALUES (?, ?, ?, '/m', 1, 0, 0)"));
        query.addBindValue(id);
        query.addBindValue(location);
        query.addBindValue(location.section(QChar('/'), -1));
        ASSERT_TRUE(query.exec()) << qPrintable(query.lastError().text());
        query.prepare(QStringLiteral(
                "INSERT INTO library (id, artist, title, location, mixxx_deleted) "
                "VALUES (?, ?, ?, ?, 0)"));
        query.addBindValue(id);
        query.addBindValue(artist);
        query.addBindValue(title);
        query.addBindValue(id);
        ASSERT_TRUE(query.exec()) << qPrintable(query.lastError().text());
    }

    /// What the library shows for a search or a smart playlist.
    Ids search(const QString& text) const {
        QSqlQuery query(internalCollection()->database());
        Ids ids;
        EXPECT_TRUE(query.exec(QStringLiteral("SELECT id FROM library WHERE ") +
                m_parser.parseQuery(text, QString())->toSql() + QStringLiteral(" ORDER BY id")))
                << qPrintable(query.lastError().text());
        while (query.next()) {
            ids.append(query.value(0).toInt());
        }
        return ids;
    }

    /// 1 written, 2 its stem, 3 heard, 4 its stem, 5 only whole lines, 6 no times,
    /// 7 stem without its original, 8 stem that was renamed later (found by its tags).
    void addSongs() {
        addSong(1, QStringLiteral("/m/2025/Ann - Paper Boats.mp3"), "Ann", "Paper Boats");
        addSong(2, QStringLiteral("/m/stems/X/Ann - Paper Boats.stem.m4a"), "Ann", "Paper Boats");
        addSong(3, QStringLiteral("/m/2025/Bo - Drift.mp3"), "Bo", "Drift");
        addSong(4, QStringLiteral("/m/stems/bo - drift.stem.mp4"), "Bo", "Drift");
        addSong(5, QStringLiteral("/m/2026/Cy - Lanterns.mp3"), "Cy", "Lanterns");
        addSong(6, QStringLiteral("/m/2026/Di - Silent.mp3"), "Di", "Silent");
        addSong(7, QStringLiteral("/m/stems/Ed - Alone.stem.m4a"), "Ed", "Alone");
        addSong(8, QStringLiteral("/m/stems/boats old.stem.m4a"), "ANN", "paper boats");
        writeFile({{QStringLiteral("2025/Ann - Paper Boats.mp3"), QStringLiteral("words"), false},
                {QStringLiteral("2025/Bo - Drift.mp3"), QStringLiteral("words"), true},
                {QStringLiteral("2026/Cy - Lanterns.mp3"), QStringLiteral("lines"), false},
                {QStringLiteral("2024/Gone - Away.mp3"), QStringLiteral("words"), false}});
    }

    QTemporaryDir m_dir;
    QDateTime m_fileTime = QDateTime::currentDateTime().addDays(-1);
    SearchQueryParser m_parser;
};

TEST_F(TimedLyricsTest, ListsTheSongsWhoseWordsCanBeShown) {
    addSongs();
    const TimedLyrics lyrics(config(), trackCollectionManager());
    EXPECT_EQ((Ids{1, 2, 3, 4, 5, 8}), search(QStringLiteral("lyrics:timed")));
    // Without the auto-generated ones: neither the song nor its stem.
    EXPECT_EQ((Ids{1, 2, 5, 8}), search(QStringLiteral("lyrics:written")));
    // The songs still without, and together with other words.
    EXPECT_EQ((Ids{6, 7}), search(QStringLiteral("-lyrics:timed")));
    EXPECT_EQ((Ids{1, 2, 8}), search(QStringLiteral("paper lyrics:timed")));
    EXPECT_EQ((Ids{1, 2, 6, 8}), search(QStringLiteral("silent | paper lyrics:timed")));
    // Anything else after "lyrics:" is plain text, as before.
    EXPECT_EQ(Ids{}, search(QStringLiteral("lyrics:nonsense")));
}

TEST_F(TimedLyricsTest, ListAndWaveformAgreeOnEverySong) {
    addSongs();
    addSong(9, QStringLiteral("/m/moved/Cy - Lanterns.mp3"), "Cy", "Lanterns");
    addSong(10, QStringLiteral("/m/stems/paper copy 10.stem.m4a"), "", "Paper Boats");
    addSong(11, QStringLiteral("/m/2027/Empty.mp3"), "Fay", "Empty");
    writeFile({{QStringLiteral("2025/Ann - Paper Boats.mp3"), QStringLiteral("words"), false},
            {QStringLiteral("2025/Bo - Drift.mp3"), QStringLiteral("words"), true},
            {QStringLiteral("2026/Cy - Lanterns.mp3"), QStringLiteral("lines"), false},
            {QStringLiteral("2027/Empty.mp3"), QStringLiteral("words"), false, QStringLiteral("[]")}});
    TimedLyrics lyrics(config(), trackCollectionManager());
    const LyricWordsLoader loader(config(), trackCollectionManager());
    const auto db = internalCollection()->database();
    const auto originals = mixxx::stemoriginal::findOriginalsOfAllStems(db);
    const auto listed = lyrics.tracksMatching(TimedLyrics::Rule::Timed);
    const auto written = lyrics.tracksMatching(TimedLyrics::Rule::Written);
    for (int id = 1; id <= 11; ++id) {
        const TrackId trackId{QVariant(id)};
        const TrackPointer pTrack = trackCollectionManager()->getTrackById(trackId);
        ASSERT_TRUE(pTrack) << id;
        EXPECT_EQ(mixxx::stemoriginal::findOriginalTrackId(db, *pTrack), originals.value(trackId))
                << id;
        const auto source = loader.sourceFor(*pTrack);
        const LyricWordsPointer pWords = source.location.isEmpty()
                ? nullptr
                : LyricWordsLoader::read(filePath(), source);
        EXPECT_EQ(pWords != nullptr, listed.contains(trackId)) << id;
        EXPECT_EQ(pWords && !pWords->heard, written.contains(trackId)) << id;
        // A track edited just now is asked for on its own.
        EXPECT_EQ(listed.contains(trackId),
                m_parser.parseQuery(QStringLiteral("lyrics:timed"), QString())->match(pTrack))
                << id;
        EXPECT_EQ(written.contains(trackId),
                m_parser.parseQuery(QStringLiteral("lyrics:written"), QString())->match(pTrack))
                << id;
    }
}

TEST_F(TimedLyricsTest, NewSongsAfterABoxSync) {
    addSongs();
    const TimedLyrics lyrics(config(), trackCollectionManager());
    EXPECT_EQ((Ids{3, 4}), search(QStringLiteral("lyrics:timed -lyrics:written")));
    writeFile({{QStringLiteral("2026/Di - Silent.mp3"), QStringLiteral("words"), false}});
    EXPECT_EQ(Ids{6}, search(QStringLiteral("lyrics:timed")));
}

TEST_F(TimedLyricsTest, WithoutWordTimesTheListIsEmpty) {
    addSongs();
    // No library yet: nothing, never everything.
    EXPECT_EQ(Ids{}, search(QStringLiteral("lyrics:timed")));
    const TimedLyrics lyrics(config(), trackCollectionManager());
    writeFile({}, false); // a file from before
    EXPECT_EQ(Ids{}, search(QStringLiteral("lyrics:timed")));
    ASSERT_TRUE(QFile::remove(filePath()));
    EXPECT_EQ(Ids{}, search(QStringLiteral("lyrics:written")));
    EXPECT_EQ(8, search(QStringLiteral("-lyrics:timed")).size());
}

TEST(TimedLyricsPlaylistsTest, BothComeOnceAndStayAwayWhenDeleted) {
    const auto lyricsOnly = [](const QList<SmartPlaylistDefinition>& playlists) {
        QStringList found;
        for (const auto& playlist : playlists) {
            if (playlist.query.startsWith(QStringLiteral("lyrics:"))) {
                found.append(playlist.name + QChar('=') + playlist.query);
            }
        }
        return found;
    };
    const QStringList both = {QStringLiteral("Lyrics: on the waveform=lyrics:timed"),
            QStringLiteral("Lyrics: on the waveform, not auto-generated=lyrics:written")};
    // He has the older ones and deleted all but one of them.
    QList<SmartPlaylistDefinition> playlists = {
            {QStringLiteral("Zouk"), QStringLiteral("genre:zouk")}};
    EXPECT_TRUE(SmartPlaylistFeature::addNewSeeds(&playlists, 4));
    EXPECT_EQ(3, playlists.size());
    EXPECT_EQ(both, lyricsOnly(playlists));
    // Next start, after deleting one.
    playlists.removeFirst();
    EXPECT_FALSE(SmartPlaylistFeature::addNewSeeds(&playlists, 5));
    EXPECT_EQ(2, playlists.size());
    // A new installation gets all.
    playlists.clear();
    EXPECT_TRUE(SmartPlaylistFeature::addNewSeeds(&playlists, 0));
    EXPECT_EQ(both, lyricsOnly(playlists));
    EXPECT_GT(playlists.size(), 10);
}

} // namespace
