#include <gtest/gtest.h>

#include <QDir>
#include <QRandomGenerator>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QVariant>
#include <algorithm>
#include <string>
#include <vector>

#include "library/lyrics/lyricsindex.h"
#include "test/mixxxtest.h"
#include "track/trackid.h"

namespace {

/// Every lyric line here is invented. Nothing from a real library goes near a test,
/// because test output ends up in public build logs.
struct Row {
    QString relPath;
    QString src;
    QStringList lines;
};

TrackId trackId(int value) {
    return TrackId(QVariant(value));
}

/// Plain O(m*n) reference for the bit-parallel search.
int referenceDistance(const std::string& p, const std::string& t) {
    const size_t m = p.size();
    std::vector<int> prev(m + 1);
    std::vector<int> cur(m + 1);
    for (size_t i = 0; i <= m; ++i) {
        prev[i] = static_cast<int>(i);
    }
    int best = static_cast<int>(m);
    for (char c : t) {
        cur[0] = 0;
        for (size_t i = 1; i <= m; ++i) {
            cur[i] = std::min({prev[i] + 1, cur[i - 1] + 1, prev[i - 1] + (p[i - 1] != c)});
        }
        best = std::min(best, cur[m]);
        std::swap(prev, cur);
    }
    return best;
}

class LyricsIndexTest : public MixxxTest {
  protected:
    QString filePath() const {
        return QDir(m_tempDir.path()).filePath(QStringLiteral("lyrics.sqlite"));
    }

    /// Writes a file in exactly the layout music-tools/lyrics/export_sqlite.py produces.
    void writeFile(const QList<Row>& rows) {
        const QString connectionName = QStringLiteral("lyrics-test-write");
        {
            QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connectionName);
            db.setDatabaseName(filePath());
            ASSERT_TRUE(db.open());
            QSqlQuery query(db);
            ASSERT_TRUE(query.exec(
                    QStringLiteral("CREATE TABLE meta(key TEXT PRIMARY KEY, value TEXT)")));
            ASSERT_TRUE(query.exec(QStringLiteral(
                    "CREATE TABLE tracks(rel_path TEXT PRIMARY KEY, artist TEXT, "
                    "title TEXT, src TEXT, lyrics TEXT)")));
            ASSERT_TRUE(query.exec(QStringLiteral(
                    "INSERT INTO meta VALUES('format', '1'), "
                    "('built_at', '2026-01-01 00:00 UTC')")));
            for (const Row& row : rows) {
                query.prepare(QStringLiteral("INSERT INTO tracks VALUES(?, '', '', ?, ?)"));
                query.addBindValue(row.relPath);
                query.addBindValue(row.src);
                query.addBindValue(row.lines.join(QChar('\n')));
                ASSERT_TRUE(query.exec());
            }
        }
        QSqlDatabase::removeDatabase(connectionName);
    }

    LyricsIndex::LibraryTrack libraryTrack(int id, const QString& location) {
        LyricsIndex::LibraryTrack track;
        track.trackId = trackId(id);
        track.location = location;
        track.durationSeconds = 200.0;
        return track;
    }

    QTemporaryDir m_tempDir;
};

TEST_F(LyricsIndexTest, FoldsCaseAccentsPunctuationAndContractions) {
    EXPECT_EQ("as long as i cool", LyricsIndex::fold(QStringLiteral("As long as I'm cool!")));
    EXPECT_EQ("as long as you cool", LyricsIndex::fold(QStringLiteral("as long as you\u2019re COOL")));
    EXPECT_EQ("coracao nao", LyricsIndex::fold(QStringLiteral("Cora\u00E7\u00E3o, n\u00E3o...")));
    EXPECT_EQ("strasse", LyricsIndex::fold(QStringLiteral("Stra\u00DFe")));
    EXPECT_EQ("don t stop", LyricsIndex::fold(QStringLiteral("  don't   stop  ")));
    EXPECT_EQ("a b", LyricsIndex::fold(QStringLiteral("a\u2014b")));
    EXPECT_EQ("", LyricsIndex::fold(QStringLiteral(" ?! ")));
}

TEST_F(LyricsIndexTest, BitParallelSearchMatchesPlainDp) {
    // Random strings over a small alphabet, so near-matches are frequent.
    QRandomGenerator rng(4711);
    const auto randomString = [&rng](int length) {
        std::string s;
        for (int i = 0; i < length; ++i) {
            s.push_back("abc d"[rng.bounded(5)]);
        }
        return s;
    };
    for (int round = 0; round < 300; ++round) {
        const std::string pattern = randomString(1 + rng.bounded(64));
        const std::string text = randomString(rng.bounded(200));
        EXPECT_EQ(referenceDistance(pattern, text),
                LyricsIndex::bestSubstringDistance(pattern, text))
                << pattern << " | " << text;
    }
    // Longer than one machine word: the DP path.
    const std::string longPattern = randomString(90);
    const std::string longText = randomString(300) + longPattern + randomString(50);
    EXPECT_EQ(0, LyricsIndex::bestSubstringDistance(longPattern, longText));
    int end = 0;
    EXPECT_EQ(0, LyricsIndex::bestSubstringDistance("needle", "hay needle hay", &end));
    EXPECT_EQ(10, end);
}

TEST_F(LyricsIndexTest, ExactPhraseScoresHundredAndNamesItsLines) {
    const auto song = LyricsIndex::makeSong(
            {QStringLiteral("Paper boats on the river"),
                    QStringLiteral("drifting slowly home tonight")},
            false);
    QString line;
    EXPECT_DOUBLE_EQ(100.0,
            LyricsIndex::scoreSong(song, LyricsIndex::fold(QStringLiteral("river drifting")), &line));
    EXPECT_EQ(QStringLiteral("Paper boats on the river / drifting slowly home tonight"), line);
    // Word boundaries: "boat" is not the phrase "boats".
    EXPECT_LT(LyricsIndex::scoreSong(song, LyricsIndex::fold(QStringLiteral("paper boat"))),
            100.0);
}

TEST_F(LyricsIndexTest, MisheardPronounBeatsSameEditCountWithoutTheKeyWord) {
    // Andy's example shape (2026-11-26): the pronoun is misheard, the long word is right.
    const auto right = LyricsIndex::makeSong(
            {QStringLiteral("we dance until the morning"),
                    QStringLiteral("as long as you're calm")},
            false);
    const auto decoy = LyricsIndex::makeSong(
            {QStringLiteral("as long as I could"), QStringLiteral("hold the evening light")},
            false);
    const std::string query = LyricsIndex::fold(QStringLiteral("as long as I'm calm"));
    QString line;
    const double rightScore = LyricsIndex::scoreSong(right, query, &line);
    EXPECT_EQ(QStringLiteral("as long as you're calm"), line);
    const double decoyScore = LyricsIndex::scoreSong(decoy, query);
    EXPECT_GT(rightScore, decoyScore + 5.0);
    EXPECT_LT(rightScore, 100.0);
    EXPECT_GE(rightScore, 70.0);
}

TEST_F(LyricsIndexTest, FuzzyMatchLongerThanTheQueryNamesOnlyItsOwnLine) {
    // "you are" is longer than "im": the match starts earlier than end - query length,
    // which must not drag the line before into the Line column (seen on screen, CP148).
    const auto song = LyricsIndex::makeSong(
            {QStringLiteral("paper boats on the river"),
                    QStringLiteral("as long as you are cool tonight")},
            false);
    QString line;
    const double score = LyricsIndex::scoreSong(
            song, LyricsIndex::fold(QStringLiteral("as long as Im cool")), &line);
    EXPECT_GT(score, LyricsIndex::kWordTierMax);
    EXPECT_EQ(QStringLiteral("as long as you are cool tonight"), line);
}

TEST_F(LyricsIndexTest, WordsInAnyOrderFallBackBelowPhraseMatches) {
    const auto song = LyricsIndex::makeSong(
            {QStringLiteral("lanterns over the harbour"),
                    QStringLiteral("nothing else to say"),
                    QStringLiteral("glowing in the rain")},
            false);
    QString line;
    const double score = LyricsIndex::scoreSong(
            song, LyricsIndex::fold(QStringLiteral("rain glowing lanterns")), &line);
    EXPECT_GT(score, 0.0);
    EXPECT_LE(score, LyricsIndex::kWordTierMax);
    EXPECT_EQ(QStringLiteral("lanterns over the harbour / nothing else to say / glowing in the rain"),
            line);
    // Nothing in common: no score at all, so the song is left out.
    EXPECT_DOUBLE_EQ(0.0,
            LyricsIndex::scoreSong(song, LyricsIndex::fold(QStringLiteral("xylophone quartz"))));
}

TEST_F(LyricsIndexTest, SearchMapsToLibraryRanksAndKeepsAtLeastMinResults) {
    writeFile({
            {QStringLiteral("a/exact.mp3"), QStringLiteral("file"),
                    {QStringLiteral("golden kites above the city")}},
            {QStringLiteral("a/close.mp3"), QStringLiteral("whisper"),
                    {QStringLiteral("golden kite above a city")}},
            {QStringLiteral("a/words.mp3"), QStringLiteral("file"),
                    {QStringLiteral("the city sleeps"), QStringLiteral("kites are golden")}},
            {QStringLiteral("a/none.mp3"), QStringLiteral("file"),
                    {QStringLiteral("completely unrelated verse")}},
            {QStringLiteral("a/notinlibrary.mp3"), QStringLiteral("file"),
                    {QStringLiteral("golden kites above the city")}},
    });
    LyricsIndex index(UserSettingsPointer{});
    ASSERT_TRUE(index.openForTesting(filePath()));
    index.setLibraryTracksForTesting({
            libraryTrack(1, QStringLiteral("C:\\Music\\myLibrary\\a\\exact.mp3")),
            libraryTrack(2, QStringLiteral("C:/Music/myLibrary/A/Close.mp3")),
            libraryTrack(3, QStringLiteral("/mnt/x/a/words.mp3")),
            libraryTrack(4, QStringLiteral("/mnt/x/a/none.mp3")),
    });

    const QList<LyricsIndex::Hit> hits = index.search(QStringLiteral("Golden kites above the city"));
    ASSERT_EQ(3, hits.size()); // none.mp3 shares nothing; notinlibrary.mp3 is not in the library
    EXPECT_EQ(trackId(1), hits.at(0).trackId);
    EXPECT_DOUBLE_EQ(100.0, hits.at(0).score);
    EXPECT_FALSE(hits.at(0).heard);
    EXPECT_EQ(trackId(2), hits.at(1).trackId);
    EXPECT_TRUE(hits.at(1).heard);
    EXPECT_GT(hits.at(1).score, hits.at(2).score);
    // Below the 70 threshold, but kept: the view always shows at least min_results.
    EXPECT_EQ(trackId(3), hits.at(2).trackId);
    EXPECT_LT(hits.at(2).score, 70.0);

    const LyricsIndex::Status status = index.status();
    EXPECT_TRUE(status.loaded);
    EXPECT_EQ(5, status.songCount);
    EXPECT_EQ(1, status.heardCount);
    EXPECT_EQ(4, status.matchedCount);

    EXPECT_TRUE(index.search(QStringLiteral("  ?!  ")).isEmpty());
}

TEST_F(LyricsIndexTest, MissingFileIsReportedNotFatal) {
    LyricsIndex index(UserSettingsPointer{});
    EXPECT_FALSE(index.openForTesting(filePath()));
    EXPECT_FALSE(index.status().error.isEmpty());
    EXPECT_TRUE(index.search(QStringLiteral("anything")).isEmpty());
}

} // namespace
