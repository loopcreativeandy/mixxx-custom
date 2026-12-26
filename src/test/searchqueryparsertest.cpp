#include <gtest/gtest.h>

#include <QDir>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QtDebug>

#include "library/searchquery.h"
#include "track/antiloop.h"
#include "library/searchqueryparser.h"
#include "library/trackset/crate/crate.h"
#include "test/librarytest.h"
#include "track/track.h"
#include "util/assert.h"

TrackPointer newTestTrack() {
    TrackPointer pTrack(Track::newTemporary());
    pTrack->setAudioProperties(
            mixxx::audio::ChannelCount(2),
            mixxx::audio::SampleRate(44100),
            mixxx::audio::Bitrate(),
            mixxx::Duration::fromSeconds(180));
    return pTrack;
}

class SearchQueryParserTest : public LibraryTest {
  protected:
    SearchQueryParserTest()
            : m_parser(internalCollection(), QStringList()) {
    }

    virtual ~SearchQueryParserTest() {
    }

    TrackId addTrackToCollection(const QString& trackLocation) {
        TrackPointer pTrack =
                getOrAddTrackByLocation(trackLocation);
        return pTrack ? pTrack->getId() : TrackId();
    }

    SearchQueryParser m_parser;

    // The expected query to be returned by CrateFilterNode
    const QString m_crateFilterQuery =
        "id IN (SELECT DISTINCT track_id FROM crate_tracks"
        " JOIN crates ON crate_id=id WHERE name LIKE '%%1%' ORDER BY track_id)";
};

TEST_F(SearchQueryParserTest, EmptySearch) {
    auto pQuery(
            m_parser.parseQuery("", QString()));

    // An empty query matches all tracks.
    TrackPointer pTrack(Track::newTemporary());
    EXPECT_TRUE(pQuery->match(pTrack));

    EXPECT_STREQ(qPrintable(QString("")),
                 qPrintable(pQuery->toSql()));
}

TEST_F(SearchQueryParserTest, OneTermOneColumn) {
    m_parser.setSearchColumns({"artist"});
    auto pQuery(
            m_parser.parseQuery("asdf", QString()));

    TrackPointer pTrack(Track::newTemporary());
    pTrack->setTitle("testASDFtest");
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->setArtist("testASDFtest");
    EXPECT_TRUE(pQuery->match(pTrack));

    EXPECT_STREQ(
            qPrintable(QString("artist IS NOT NULL AND artist LIKE '%asdf%'")),
            qPrintable(pQuery->toSql()));
}

TEST_F(SearchQueryParserTest, OneTermMultipleColumns) {
    m_parser.setSearchColumns({"artist", "album"});
    auto pQuery(
            m_parser.parseQuery("asdf", QString()));

    TrackPointer pTrack(Track::newTemporary());
    pTrack->setTitle("testASDFtest");
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->setAlbum("testASDFtest");
    EXPECT_TRUE(pQuery->match(pTrack));

    EXPECT_STREQ(qPrintable(QString(
                         "(artist IS NOT NULL AND artist LIKE '%asdf%') OR "
                         "(album IS NOT NULL AND album LIKE '%asdf%')")),
            qPrintable(pQuery->toSql()));
}

TEST_F(SearchQueryParserTest, OneTermMultipleColumnsNegation) {
    m_parser.setSearchColumns({"artist", "album"});
    auto pQuery(
            m_parser.parseQuery("-asdf", QString()));

    TrackPointer pTrack(Track::newTemporary());
    pTrack->setTitle("testASDFtest");
    EXPECT_TRUE(pQuery->match(pTrack));
    pTrack->setAlbum("testASDFtest");
    EXPECT_FALSE(pQuery->match(pTrack));

    EXPECT_STREQ(qPrintable(QString(
                         "NOT ((artist IS NOT NULL AND artist LIKE '%asdf%') "
                         "OR (album IS NOT NULL AND album LIKE '%asdf%'))")),
            qPrintable(pQuery->toSql()));
}

TEST_F(SearchQueryParserTest, MultipleTermsOneColumn) {
    m_parser.setSearchColumns({"artist"});
    auto pQuery(
            m_parser.parseQuery("asdf zxcv", QString()));

    TrackPointer pTrack(Track::newTemporary());
    pTrack->setTitle("test zXcV test");
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->setArtist("test zXcV test asDf");
    EXPECT_TRUE(pQuery->match(pTrack));

    EXPECT_STREQ(qPrintable(QString(
                         "(artist IS NOT NULL AND artist LIKE '%asdf%') AND "
                         "(artist IS NOT NULL AND artist LIKE '%zxcv%')")),
            qPrintable(pQuery->toSql()));
}

TEST_F(SearchQueryParserTest, MultipleTermsMultipleColumns) {
    m_parser.setSearchColumns({"artist", "album"});
    auto pQuery(
            m_parser.parseQuery("asdf zxcv", QString()));

    TrackPointer pTrack(Track::newTemporary());
    pTrack->setTitle("asdf zxcv");
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->setArtist("zXcV");
    pTrack->setAlbum("asDF");
    EXPECT_TRUE(pQuery->match(pTrack));
    pTrack->setArtist("");
    pTrack->setAlbum("ASDF ZXCV");
    EXPECT_TRUE(pQuery->match(pTrack));

    EXPECT_STREQ(qPrintable(QString(
                         "((artist IS NOT NULL AND artist LIKE '%asdf%') OR "
                         "(album IS NOT NULL AND album LIKE '%asdf%')) "
                         "AND ((artist IS NOT NULL AND artist LIKE '%zxcv%') "
                         "OR (album IS NOT NULL AND album LIKE '%zxcv%'))")),
            qPrintable(pQuery->toSql()));
}

TEST_F(SearchQueryParserTest, MultipleTermsMultipleColumnsNegation) {
    m_parser.setSearchColumns({"artist", "album"});
    auto pQuery(
            m_parser.parseQuery("asdf -zxcv", QString()));

    TrackPointer pTrack(Track::newTemporary());
    pTrack->setTitle("asdf zxcv");
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->setAlbum("asDF");
    EXPECT_TRUE(pQuery->match(pTrack));
    pTrack->setArtist("zXcV");
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->setArtist("");
    pTrack->setAlbum("ASDF ZXCV");
    EXPECT_FALSE(pQuery->match(pTrack));

    EXPECT_STREQ(
            qPrintable(QString(
                    "((artist IS NOT NULL AND artist LIKE '%asdf%') OR (album "
                    "IS NOT NULL AND album LIKE '%asdf%')) "
                    "AND (NOT ((artist IS NOT NULL AND artist LIKE '%zxcv%') "
                    "OR (album IS NOT NULL AND album LIKE '%zxcv%')))")),
            qPrintable(pQuery->toSql()));
}

TEST_F(SearchQueryParserTest, TextFilter) {
    m_parser.setSearchColumns({"artist", "album"});
    auto pQuery(
            m_parser.parseQuery("comment:asdf", QString()));

    TrackPointer pTrack(Track::newTemporary());
    pTrack->setArtist("asdf");
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->setComment("test ASDF test");
    EXPECT_TRUE(pQuery->match(pTrack));

    EXPECT_STREQ(
            qPrintable(QString("comment IS NOT NULL AND comment LIKE '%asdf%'")),
            qPrintable(pQuery->toSql()));
}

TEST_F(SearchQueryParserTest, TextFilterEquals) {
    m_parser.setSearchColumns({"artist", "album"});
    auto pQuery(m_parser.parseQuery("comment:=\"asdf\"", QString()));

    TrackPointer pTrack(Track::newTemporary());
    pTrack->setComment("test ASDF test");
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->setComment("ASDF");
    EXPECT_TRUE(pQuery->match(pTrack));

    EXPECT_STREQ(
            qPrintable(QString("comment IS NOT NULL AND comment LIKE 'asdf'")),
            qPrintable(pQuery->toSql()));

    // Incomplete quoting should use StringMatch::Contains,
    // i.e. equal to 'comment:asdf'
    pQuery = m_parser.parseQuery("comment:=\"asdf", QString());

    pTrack->setComment("test ASDF test");
    EXPECT_TRUE(pQuery->match(pTrack));

    EXPECT_STREQ(
            qPrintable(QString("comment IS NOT NULL AND comment LIKE '%asdf%'")),
            qPrintable(pQuery->toSql()));
}

TEST_F(SearchQueryParserTest, TextFilterEmpty) {
    m_parser.setSearchColumns({"artist", "album"});
    // An empty argument should pass everything.
    auto pQuery(
            m_parser.parseQuery("comment:", QString()));

    TrackPointer pTrack(Track::newTemporary());
    pTrack->setComment("test ASDF test");
    EXPECT_TRUE(pQuery->match(pTrack));

    EXPECT_STREQ(
        qPrintable(QString("")),
        qPrintable(pQuery->toSql()));
}

TEST_F(SearchQueryParserTest, TextFilterQuote) {
    m_parser.setSearchColumns({"artist", "album"});
    auto pQuery(
            m_parser.parseQuery("comment:\"asdf zxcv\"", QString()));

    TrackPointer pTrack(Track::newTemporary());
    pTrack->setArtist("asdf zxcv");
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->setComment("test ASDF zxcv test");
    EXPECT_TRUE(pQuery->match(pTrack));

    EXPECT_STREQ(
            qPrintable(QString("comment IS NOT NULL AND comment LIKE '%asdf zxcv%'")),
            qPrintable(pQuery->toSql()));
}

TEST_F(SearchQueryParserTest, TextFilterQuote_NoEndQuoteTakesWholeQuery) {
    m_parser.setSearchColumns({"artist", "album"});
    auto pQuery(
            m_parser.parseQuery("comment:\"asdf zxcv qwer", QString()));

    TrackPointer pTrack(Track::newTemporary());
    pTrack->setArtist("asdf zxcv qwer");
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->setComment("test ASDF zxcv qwer test");
    EXPECT_TRUE(pQuery->match(pTrack));

    EXPECT_STREQ(
            qPrintable(QString("comment IS NOT NULL AND comment LIKE '%asdf zxcv qwer%'")),
            qPrintable(pQuery->toSql()));
}

TEST_F(SearchQueryParserTest, TextFilterAllowsSpace) {
    m_parser.setSearchColumns({"artist", "album"});
    auto pQuery(
            m_parser.parseQuery("comment: asdf", QString()));

    TrackPointer pTrack(Track::newTemporary());
    pTrack->setArtist("asdf");
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->setComment("test ASDF test");
    EXPECT_TRUE(pQuery->match(pTrack));

    EXPECT_STREQ(
            qPrintable(QString("comment IS NOT NULL AND comment LIKE '%asdf%'")),
            qPrintable(pQuery->toSql()));
}

TEST_F(SearchQueryParserTest, TextFilterQuotes) {
    m_parser.setSearchColumns({"artist", "album"});
    auto pQuery(
            m_parser.parseQuery("comment:\"asdf ewe\"", QString()));

    TrackPointer pTrack(Track::newTemporary());
    pTrack->setArtist("asdf");
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->setComment("test ASDF ewetest");
    EXPECT_TRUE(pQuery->match(pTrack));

    EXPECT_STREQ(
            qPrintable(QString("comment IS NOT NULL AND comment LIKE '%asdf ewe%'")),
            qPrintable(pQuery->toSql()));
}

TEST_F(SearchQueryParserTest, TextFilterDecoration) {
    m_parser.setSearchColumns({"artist", "album"});
    auto pQuery(m_parser.parseQuery(
            QString::fromUtf8("comment:\"asdf\xC2\xB0 ewe\""),
            QString())); // with ˚

    TrackPointer pTrack(Track::newTemporary());
    pTrack->setArtist("asdf");
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->setComment("test ASDF  ewetest");
    EXPECT_FALSE(pQuery->match(pTrack));

    pTrack->setComment(QString::fromUtf8("comment:\"asdf\xC2\xB0 ewe\""));
    EXPECT_TRUE(pQuery->match(pTrack));

    qDebug() << pQuery->toSql();

    EXPECT_STREQ(qPrintable(QString::fromUtf8("comment IS NOT NULL AND comment "
                                              "LIKE '%asdf\xC2\xB0 ewe%'")),
            qPrintable(pQuery->toSql()));
}

TEST_F(SearchQueryParserTest, TextFilterTrailingSpace) {
    m_parser.setSearchColumns({"artist", "album"});
    auto pQuery(
            m_parser.parseQuery("comment:\"asdf \"", QString()));

    TrackPointer pTrack(Track::newTemporary());
    pTrack->setArtist("asdf");
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->setComment("test ASDF test");
    EXPECT_TRUE(pQuery->match(pTrack));

    EXPECT_STREQ(
            qPrintable(QString("comment IS NOT NULL AND comment LIKE '%asdf _%'")),
            qPrintable(pQuery->toSql()));

    // We allow to search for two consequitve spaces
    auto pQuery2(
            m_parser.parseQuery("comment:\"  \"", QString()));

    EXPECT_FALSE(pQuery2->match(pTrack));

    EXPECT_STREQ(
            qPrintable(QString("comment IS NOT NULL AND comment LIKE '%  _%'")),
            qPrintable(pQuery2->toSql()));
}

TEST_F(SearchQueryParserTest, TextFilterNegation) {
    m_parser.setSearchColumns({"artist", "album"});
    auto pQuery(
            m_parser.parseQuery("-comment: asdf", QString()));

    TrackPointer pTrack(Track::newTemporary());
    pTrack->setArtist("asdf");
    EXPECT_TRUE(pQuery->match(pTrack));
    pTrack->setComment("test ASDF test");
    EXPECT_FALSE(pQuery->match(pTrack));

    EXPECT_STREQ(
            qPrintable(QString("NOT (comment IS NOT NULL AND comment LIKE '%asdf%')")),
            qPrintable(pQuery->toSql()));
}

TEST_F(SearchQueryParserTest, NumericFilter) {
    m_parser.setSearchColumns({"artist", "album"});
    auto pQuery(m_parser.parseQuery("bitrate:127", QString()));

    TrackPointer pTrack = newTestTrack();
    pTrack->setBitrate(128);
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->setBitrate(127);
    EXPECT_TRUE(pQuery->match(pTrack));

    EXPECT_STREQ(
            qPrintable(QString("bitrate = 127")),
            qPrintable(pQuery->toSql()));
}

TEST_F(SearchQueryParserTest, NumericFilterYear) {
    m_parser.setSearchColumns({"year"});

    auto pQuery(
            m_parser.parseQuery("year:1969", QString()));

    TrackPointer pTrack = newTestTrack();
    EXPECT_FALSE(pQuery->match(pTrack));
    // Note: The sourounding spaces are checking that a user input is popperly trimmed.
    pTrack->setYear(" 1969-08-15 ");
    EXPECT_TRUE(pQuery->match(pTrack));
    pTrack->setYear(" 19690815 ");
    EXPECT_TRUE(pQuery->match(pTrack));
    pTrack->setYear(" 1969-extra ");
    EXPECT_TRUE(pQuery->match(pTrack));

    EXPECT_STREQ(
            qPrintable(QStringLiteral("CAST(substr(year,1,4) AS INTEGER) = 1969")),
            qPrintable(pQuery->toSql()));
}

TEST_F(SearchQueryParserTest, NumericFilterEmpty) {
    m_parser.setSearchColumns({"artist", "album"});
    auto pQuery(m_parser.parseQuery("bitrate:", QString()));

    TrackPointer pTrack = newTestTrack();
    pTrack->setBitrate(127);
    EXPECT_TRUE(pQuery->match(pTrack));

    EXPECT_STREQ(
        qPrintable(QString("")),
        qPrintable(pQuery->toSql()));
}

TEST_F(SearchQueryParserTest, NumericFilterNegation) {
    m_parser.setSearchColumns({"artist", "album"});
    auto pQuery(m_parser.parseQuery("-bitrate:127", QString()));

    TrackPointer pTrack = newTestTrack();
    pTrack->setBitrate(129);
    EXPECT_TRUE(pQuery->match(pTrack));
    pTrack->setBitrate(127);
    EXPECT_FALSE(pQuery->match(pTrack));

    EXPECT_STREQ(
            qPrintable(QString("NOT (bitrate = 127)")),
            qPrintable(pQuery->toSql()));
}

TEST_F(SearchQueryParserTest, NumericFilterAllowsSpace) {
    m_parser.setSearchColumns({"artist", "album"});
    auto pQuery(m_parser.parseQuery("bitrate: 127", QString()));

    TrackPointer pTrack = newTestTrack();
    pTrack->setBitrate(128);
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->setBitrate(127);
    EXPECT_TRUE(pQuery->match(pTrack));

    EXPECT_STREQ(qPrintable(QString("bitrate = 127")),
            qPrintable(pQuery->toSql()));
}

TEST_F(SearchQueryParserTest, NumericFilterOperators) {
    m_parser.setSearchColumns({"artist", "album"});
    auto pQuery(m_parser.parseQuery("bitrate:>127", QString()));

    TrackPointer pTrack = newTestTrack();
    pTrack->setBitrate(127);
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->setBitrate(128);
    EXPECT_TRUE(pQuery->match(pTrack));
    EXPECT_STREQ(
            qPrintable(QString("bitrate > 127")),
            qPrintable(pQuery->toSql()));

    pQuery = m_parser.parseQuery("bitrate:>=127", QString());
    pTrack->setBitrate(126);
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->setBitrate(127);
    EXPECT_TRUE(pQuery->match(pTrack));
    EXPECT_STREQ(
            qPrintable(QString("bitrate >= 127")),
            qPrintable(pQuery->toSql()));

    pQuery = m_parser.parseQuery("bitrate:<127", QString());
    pTrack->setBitrate(127);
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->setBitrate(126);
    EXPECT_TRUE(pQuery->match(pTrack));
    EXPECT_STREQ(
            qPrintable(QString("bitrate < 127")),
            qPrintable(pQuery->toSql()));

    pQuery = m_parser.parseQuery("bitrate:<=127", QString());
    pTrack->setBitrate(129);
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->setBitrate(127);
    EXPECT_TRUE(pQuery->match(pTrack));
    EXPECT_STREQ(
            qPrintable(QString("bitrate <= 127")),
            qPrintable(pQuery->toSql()));

    pQuery = m_parser.parseQuery("bitrate:=127", QString());
    pTrack->setBitrate(129);
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->setBitrate(127);
    EXPECT_TRUE(pQuery->match(pTrack));
    EXPECT_STREQ(
            qPrintable(QString("bitrate = 127")),
            qPrintable(pQuery->toSql()));
}

TEST_F(SearchQueryParserTest, NumericRangeFilter) {
    m_parser.setSearchColumns({"artist", "album"});
    auto pQuery(m_parser.parseQuery("bitrate:127-129", QString()));

    TrackPointer pTrack = newTestTrack();
    pTrack->setBitrate(125);
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->setBitrate(127);
    EXPECT_TRUE(pQuery->match(pTrack));
    pTrack->setBitrate(129);
    EXPECT_TRUE(pQuery->match(pTrack));

    EXPECT_STREQ(
            qPrintable(QString("bitrate BETWEEN 127 AND 129")),
            qPrintable(pQuery->toSql()));
}

TEST_F(SearchQueryParserTest, BpmFilter) {
    m_parser.setSearchColumns({"artist", "album"});

    // Test BpmFilter's MatchModes:

    // HalveDouble even
    auto pQuery = m_parser.parseQuery("bpm:126", QString());
    TrackPointer pTrack = newTestTrack();
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->trySetBpm(126.13);
    EXPECT_TRUE(pQuery->match(pTrack));

    EXPECT_STREQ(
            qPrintable(QString("(bpm >= 125.95 AND bpm < 127) OR "
                               "(bpm >= 62.95 AND bpm < 64) OR "
                               "(bpm >= 251.95 AND bpm < 254)")),
            qPrintable(pQuery->toSql()));

    // HalveDouble uneven
    pQuery = m_parser.parseQuery("bpm:127", QString());
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->trySetBpm(127.13);
    EXPECT_TRUE(pQuery->match(pTrack));

    EXPECT_STREQ(
            qPrintable(QString("(bpm >= 126.95 AND bpm < 128) OR "
                               "(bpm >= 62.95 AND bpm < 64.5) OR "
                               "(bpm >= 253.95 AND bpm < 256)")),
            qPrintable(pQuery->toSql()));

    // HalveDoubleStrict
    pQuery = m_parser.parseQuery("bpm:127.12", QString());
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->trySetBpm(127.12);
    EXPECT_TRUE(pQuery->match(pTrack));

    EXPECT_STREQ(
            qPrintable(QString("(bpm BETWEEN 127.115 AND 127.125) OR "
                               "(bpm BETWEEN 63.555 AND 63.565) OR "
                               "(bpm BETWEEN 254.235 AND 254.245)")),
            qPrintable(pQuery->toSql()));

    // ExplicitStrict
    // '=' omits halve/double ==> MatchMode::Explicit
    // decimals engage Strict mode
    pQuery = m_parser.parseQuery("bpm:=127.12", QString());
    EXPECT_TRUE(pQuery->match(pTrack));
    pTrack->trySetBpm(127.13);
    EXPECT_FALSE(pQuery->match(pTrack));

    EXPECT_STREQ(
            qPrintable(QString("bpm BETWEEN 127.115 AND 127.125")),
            qPrintable(pQuery->toSql()));

    // Range
    pQuery = m_parser.parseQuery("bpm:127.12-129", QString());
    pTrack->trySetBpm(125);
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->trySetBpm(127.12);
    EXPECT_TRUE(pQuery->match(pTrack));
    pTrack->trySetBpm(129);
    EXPECT_TRUE(pQuery->match(pTrack));

    EXPECT_STREQ(
            qPrintable(QString("bpm BETWEEN 127.12 AND 129")),
            qPrintable(pQuery->toSql()));

    // Fuzzy
    // Should be enabled by default and default range is 6% (= 75% of default
    // pitch slider range)
    pQuery = m_parser.parseQuery("~bpm:100", QString());
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->trySetBpm(106);
    EXPECT_TRUE(pQuery->match(pTrack));
    pTrack->trySetBpm(94);
    EXPECT_TRUE(pQuery->match(pTrack));

    EXPECT_STREQ(
            qPrintable(QString("(bpm >= 94 AND bpm < 106) OR (bpm >= 47 AND "
                               "bpm < 53) OR (bpm >= 188 AND bpm < 212)")),
            qPrintable(pQuery->toSql()));

    // Test empty BPM (incomplete query)
    pQuery = m_parser.parseQuery("bpm:", QString());
    EXPECT_TRUE(pQuery->match(pTrack));

    EXPECT_STREQ(
            qPrintable(QString("")),
            qPrintable(pQuery->toSql()));

    // Null
    pQuery = m_parser.parseQuery("bpm:\"\"", QString());
    EXPECT_FALSE(pQuery->match(pTrack));

    EXPECT_STREQ(
            qPrintable(QString("bpm IS 0")),
            qPrintable(pQuery->toSql()));
    // Null
    pQuery = m_parser.parseQuery("bpm:00.0", QString());
    EXPECT_FALSE(pQuery->match(pTrack));

    EXPECT_STREQ(
            qPrintable(QString("bpm IS 0")),
            qPrintable(pQuery->toSql()));
    // Null
    pQuery = m_parser.parseQuery("bpm:-", QString());
    EXPECT_FALSE(pQuery->match(pTrack));

    EXPECT_STREQ(
            qPrintable(QString("bpm IS 0")),
            qPrintable(pQuery->toSql()));

    // Invalid ~bpm:= | ~bpm:12-34
    pQuery = m_parser.parseQuery("~bpm:=106", QString());
    EXPECT_FALSE(pQuery->match(pTrack));

    EXPECT_STREQ(
            qPrintable(QString("bpm IS NULL")),
            qPrintable(pQuery->toSql()));
}

TEST_F(SearchQueryParserTest, MultipleFilters) {
    m_parser.setSearchColumns({"artist", "title"});
    auto pQuery(
            m_parser.parseQuery("bpm:127.12-129 artist:\"com truise\" Colorvision", QString()));

    TrackPointer pTrack = newTestTrack();
    pTrack->trySetBpm(128);
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->setArtist("Com Truise");
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->setTitle("Colorvision");
    EXPECT_TRUE(pQuery->match(pTrack));

    EXPECT_STREQ(
            qPrintable(QString(
                    "(bpm BETWEEN 127.12 AND 129) AND "
                    "((artist IS NOT NULL AND artist LIKE '%com truise%') OR "
                    "(album_artist IS NOT NULL AND album_artist LIKE '%com "
                    "truise%')) AND "
                    "((artist IS NOT NULL AND artist LIKE '%colorvision%') OR "
                    "(title IS NOT NULL AND title LIKE '%colorvision%'))")),
            qPrintable(pQuery->toSql()));
}

TEST_F(SearchQueryParserTest, ExtraFilterAppended) {
    m_parser.setSearchColumns({"artist"});
    auto pQuery(
            m_parser.parseQuery("asdf", "1 > 2"));

    TrackPointer pTrack = newTestTrack();
    pTrack->setArtist("zxcv");
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->setArtist("asdf");
    EXPECT_TRUE(pQuery->match(pTrack));

    EXPECT_STREQ(
            qPrintable(QString("(1 > 2) AND (artist IS NOT NULL AND artist LIKE '%asdf%')")),
            qPrintable(pQuery->toSql()));
}

TEST_F(SearchQueryParserTest, HumanReadableDurationSearch) {
    m_parser.setSearchColumns({"artist", "album"});
    auto pQuery(
            m_parser.parseQuery("duration:1:30", QString()));

    TrackPointer pTrack = newTestTrack();
    pTrack->setDuration(91);
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->setDuration(90);
    EXPECT_TRUE(pQuery->match(pTrack));

    EXPECT_STREQ(
        qPrintable(QString("duration = 90")),
        qPrintable(pQuery->toSql()));

    pQuery = m_parser.parseQuery("duration:1m30s", QString());
    pTrack->setDuration(91);
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->setDuration(90);
    EXPECT_TRUE(pQuery->match(pTrack));

    EXPECT_STREQ(
        qPrintable(QString("duration = 90")),
        qPrintable(pQuery->toSql()));

    pQuery = m_parser.parseQuery("duration:90", QString());
    pTrack->setDuration(91);
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->setDuration(90);
    EXPECT_TRUE(pQuery->match(pTrack));

    EXPECT_STREQ(
        qPrintable(QString("duration = 90")),
        qPrintable(pQuery->toSql()));
}

TEST_F(SearchQueryParserTest, HumanReadableDurationSearchWithOperators) {
    m_parser.setSearchColumns({"artist", "album"});
    auto pQuery(
            m_parser.parseQuery("duration:>1:30", QString()));

    TrackPointer pTrack = newTestTrack();
    pTrack->setDuration(89);
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->setDuration(91);
    EXPECT_TRUE(pQuery->match(pTrack));
    EXPECT_STREQ(
        qPrintable(QString("duration > 90")),
        qPrintable(pQuery->toSql()));

    pQuery = m_parser.parseQuery("duration:>=90", QString());
    pTrack->setDuration(89);
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->setDuration(90);
    EXPECT_TRUE(pQuery->match(pTrack));
    EXPECT_STREQ(
        qPrintable(QString("duration >= 90")),
        qPrintable(pQuery->toSql()));

    pQuery = m_parser.parseQuery("duration:>=1:30", QString());
    pTrack->setDuration(89);
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->setDuration(90);
    EXPECT_TRUE(pQuery->match(pTrack));
    EXPECT_STREQ(
        qPrintable(QString("duration >= 90")),
        qPrintable(pQuery->toSql()));

    pQuery = m_parser.parseQuery("duration:<2:30", QString());
    pTrack->setDuration(151);
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->setDuration(89);
    EXPECT_TRUE(pQuery->match(pTrack));
    EXPECT_STREQ(
        qPrintable(QString("duration < 150")),
        qPrintable(pQuery->toSql()));

    pQuery = m_parser.parseQuery("duration:<=2:30", QString());
    pTrack->setDuration(191);
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->setDuration(150);
    EXPECT_TRUE(pQuery->match(pTrack));
    EXPECT_STREQ(
        qPrintable(QString("duration <= 150")),
        qPrintable(pQuery->toSql()));

    pQuery = m_parser.parseQuery("duration:<=150", QString());
    pTrack->setDuration(191);
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->setDuration(150);
    EXPECT_TRUE(pQuery->match(pTrack));
    EXPECT_STREQ(
        qPrintable(QString("duration <= 150")),
        qPrintable(pQuery->toSql()));

    pQuery = m_parser.parseQuery("duration:<=2m30s", QString());
    pTrack->setDuration(191);
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->setDuration(150);
    EXPECT_TRUE(pQuery->match(pTrack));
    EXPECT_STREQ(
        qPrintable(QString("duration <= 150")),
        qPrintable(pQuery->toSql()));

    pQuery = m_parser.parseQuery("duration:<=2m", QString());
    pTrack->setDuration(191);
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->setDuration(110);
    EXPECT_TRUE(pQuery->match(pTrack));
    EXPECT_STREQ(
        qPrintable(QString("duration <= 120")),
        qPrintable(pQuery->toSql()));

    pQuery = m_parser.parseQuery("duration:<=2:", QString());
    pTrack->setDuration(191);
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->setDuration(110);
    EXPECT_TRUE(pQuery->match(pTrack));
    EXPECT_STREQ(
        qPrintable(QString("duration <= 120")),
        qPrintable(pQuery->toSql()));

    pQuery = m_parser.parseQuery("duration:>=1:3", QString());
    pTrack->setDuration(60);
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->setDuration(150);
    EXPECT_TRUE(pQuery->match(pTrack));
    EXPECT_STREQ(
        qPrintable(QString("duration >= 63")),
        qPrintable(pQuery->toSql()));

    // Seconds out of range
    pQuery = m_parser.parseQuery("duration:>=1:60", QString());
    pTrack->setDuration(60);
    EXPECT_FALSE(pQuery->match(pTrack));
    EXPECT_TRUE(pQuery->toSql().isEmpty());
}

TEST_F(SearchQueryParserTest, HumanReadableDurationSearchwithRangeFilter) {
    m_parser.setSearchColumns({"artist", "album"});
    auto pQuery(
            m_parser.parseQuery("duration:2:30-3:20", QString()));

    TrackPointer pTrack = newTestTrack();
    pTrack->setDuration(80);
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->setDuration(150);
    EXPECT_TRUE(pQuery->match(pTrack));
    pTrack->setDuration(199);
    EXPECT_TRUE(pQuery->match(pTrack));

    EXPECT_STREQ(
            qPrintable(QString("duration BETWEEN 150 AND 200")),
            qPrintable(pQuery->toSql()));

    pQuery = m_parser.parseQuery("duration:2:30-200", QString());
    pTrack->setDuration(80);
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->setDuration(150);
    EXPECT_TRUE(pQuery->match(pTrack));
    pTrack->setDuration(199);
    EXPECT_TRUE(pQuery->match(pTrack));

    EXPECT_STREQ(
            qPrintable(QString("duration BETWEEN 150 AND 200")),
            qPrintable(pQuery->toSql()));

    pQuery = m_parser.parseQuery("duration:150-200", QString());
    pTrack->setDuration(80);
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->setDuration(150);
    EXPECT_TRUE(pQuery->match(pTrack));
    pTrack->setDuration(199);
    EXPECT_TRUE(pQuery->match(pTrack));

    EXPECT_STREQ(
            qPrintable(QString("duration BETWEEN 150 AND 200")),
            qPrintable(pQuery->toSql()));

    pQuery = m_parser.parseQuery("duration:2m30s-3m20s", QString());
    pTrack->setDuration(80);
    EXPECT_FALSE(pQuery->match(pTrack));
    pTrack->setDuration(150);
    EXPECT_TRUE(pQuery->match(pTrack));
    pTrack->setDuration(199);
    EXPECT_TRUE(pQuery->match(pTrack));

    EXPECT_STREQ(
            qPrintable(QString("duration BETWEEN 150 AND 200")),
            qPrintable(pQuery->toSql()));
}

TEST_F(SearchQueryParserTest, CrateFilter) {
    // User's search term
    QString searchTerm = "test";

    // Parse the user query
    auto pQuery(m_parser.parseQuery(QString("crate: %1").arg(searchTerm), QString()));

    // locations for test tracks
    const QString kTrackALocationTest(getTestFile(QStringLiteral("-jpg.mp3")));
    const QString kTrackBLocationTest(getTestFile(QStringLiteral("-png.mp3")));

    // Create new crate and add it to the collection
    Crate testCrate;
    testCrate.setName(searchTerm);
    CrateId testCrateId;
    internalCollection()->insertCrate(testCrate, &testCrateId);

    // Add the track in the collection
    TrackId trackAId = addTrackToCollection(kTrackALocationTest);
    TrackPointer pTrackA(Track::newDummy(kTrackALocationTest, trackAId));
    TrackId trackBId = addTrackToCollection(kTrackBLocationTest);
    TrackPointer pTrackB(Track::newDummy(kTrackBLocationTest, trackBId));

    // Add track A to the newly created crate
    QList<TrackId> trackIds;
    trackIds << trackAId;
    internalCollection()->addCrateTracks(testCrateId, trackIds);

    EXPECT_TRUE(pQuery->match(pTrackA));
    EXPECT_FALSE(pQuery->match(pTrackB));

    EXPECT_STREQ(
                 qPrintable(m_crateFilterQuery.arg(searchTerm)),
                 qPrintable(pQuery->toSql()));
}

TEST_F(SearchQueryParserTest, ShortCrateFilter) {
    // User's search term
    QString crateName = "somecrate";
    QString searchTerm = "ecrat";
    m_parser.setSearchColumns({"crate", "artist", "comment"});
    // Parse the user query
    auto pQuery(m_parser.parseQuery(QString("%1").arg(searchTerm), QString()));

    // locations for test tracks
    const QString kTrackALocationTest(getTestFile(QStringLiteral("-jpg.mp3")));
    const QString kTrackBLocationTest(getTestFile(QStringLiteral("-png.mp3")));
    const QString kTrackCLocationTest(getTestFile(QStringLiteral("-vbr.mp3")));

    // Create new crate and add it to the collection
    Crate testCrate;
    testCrate.setName(crateName);
    CrateId testCrateId;
    internalCollection()->insertCrate(testCrate, &testCrateId);

    // Add the track in the collection
    TrackId trackAId = addTrackToCollection(kTrackALocationTest);
    TrackPointer pTrackA(Track::newDummy(kTrackALocationTest, trackAId));
    TrackId trackBId = addTrackToCollection(kTrackBLocationTest);
    TrackPointer pTrackB(Track::newDummy(kTrackBLocationTest, trackBId));
    TrackId trackCId = addTrackToCollection(kTrackCLocationTest);
    TrackPointer pTrackC(Track::newDummy(kTrackCLocationTest, trackCId));
    pTrackC->setComment("garbage somecrate garbage");

    // Add track A to the newly created crate
    QList<TrackId> trackIds;
    trackIds << trackAId;
    internalCollection()->addCrateTracks(testCrateId, trackIds);

    EXPECT_TRUE(pQuery->match(pTrackA));
    EXPECT_FALSE(pQuery->match(pTrackB));
    EXPECT_TRUE(pQuery->match(pTrackC));
}

TEST_F(SearchQueryParserTest, CrateFilterEmpty) {
    // Empty should match everything
    auto pQuery(m_parser.parseQuery(QString("crate: "), QString()));

    TrackPointer pTrackA(Track::newTemporary());

    EXPECT_TRUE(pQuery->match(pTrackA));

    EXPECT_STREQ(
                 qPrintable(""),
                 qPrintable(pQuery->toSql()));
}

// Checks if the crate filter works with quoted text with whitespaces
TEST_F(SearchQueryParserTest, CrateFilterQuote){
    // User's search term
    QString searchTerm = "test with whitespace";

    // Parse the user query
    auto pQuery(m_parser.parseQuery(QString("crate: \"%1\"").arg(searchTerm), QString()));

    // locations for test tracks
    const QString kTrackALocationTest(getTestFile(QStringLiteral("-jpg.mp3")));
    const QString kTrackBLocationTest(getTestFile(QStringLiteral("-png.mp3")));

    // Create new crate and add it to the collection
    Crate testCrate;
    testCrate.setName(searchTerm);
    CrateId testCrateId;
    internalCollection()->insertCrate(testCrate, &testCrateId);

    // Add the tracks in the collection
    TrackId trackAId = addTrackToCollection(kTrackALocationTest);
    TrackPointer pTrackA(Track::newDummy(kTrackALocationTest, trackAId));
    TrackId trackBId = addTrackToCollection(kTrackBLocationTest);
    TrackPointer pTrackB(Track::newDummy(kTrackBLocationTest, trackBId));

    // Add track A to the newly created crate
    QList<TrackId> trackIds;
    trackIds << trackAId;
    internalCollection()->addCrateTracks(testCrateId, trackIds);

    EXPECT_TRUE(pQuery->match(pTrackA));
    EXPECT_FALSE(pQuery->match(pTrackB));

    EXPECT_STREQ(
                 qPrintable(m_crateFilterQuery.arg(searchTerm)),
                 qPrintable(pQuery->toSql()));
}

// Tests if the crate filter works along with other filters (artist)
TEST_F(SearchQueryParserTest, CrateFilterWithOther){
    QStringList searchColumns;
    searchColumns << "artist"
                  << "album";

    // User's search term
    QString searchTerm = "test";

    // Parse the user query
    auto pQuery(m_parser.parseQuery(QString("crate: %1 artist: asdf").arg(searchTerm), QString()));

    // locations for test tracks
    const QString kTrackALocationTest(getTestFile(QStringLiteral("-jpg.mp3")));
    const QString kTrackBLocationTest(getTestFile(QStringLiteral("-png.mp3")));

    // Create new crate and add it to the collection
    Crate testCrate;
    testCrate.setName(searchTerm);
    CrateId testCrateId;
    internalCollection()->insertCrate(testCrate, &testCrateId);

    // Add the tracks in the collection
    TrackId trackAId = addTrackToCollection(kTrackALocationTest);
    TrackPointer pTrackA(Track::newDummy(kTrackALocationTest, trackAId));
    TrackId trackBId = addTrackToCollection(kTrackBLocationTest);
    TrackPointer pTrackB(Track::newDummy(kTrackBLocationTest, trackBId));

    // Add trackA to the newly created crate
    QList<TrackId> trackIds;
    trackIds << trackAId;
    internalCollection()->addCrateTracks(testCrateId, trackIds);

    pTrackA->setArtist("asdf");
    pTrackB->setArtist("asdf");

    EXPECT_TRUE(pQuery->match(pTrackA));
    EXPECT_FALSE(pQuery->match(pTrackB));

    EXPECT_STREQ(qPrintable("(" + m_crateFilterQuery.arg(searchTerm) +
                         ") AND ((artist IS NOT NULL AND artist LIKE '%asdf%') "
                         "OR (album_artist IS NOT NULL AND album_artist LIKE "
                         "'%asdf%'))"),
            qPrintable(pQuery->toSql()));
}

TEST_F(SearchQueryParserTest, CrateFilterWithCrateFilterAndNegation){
    // User's search term
    QString searchTermA = "testA'1"; // Also a test if "'" is escaped #9419
    QString searchTermAEsc = "testA''1";
    QString searchTermB = "testB";

    // Parse the user query
    auto pQueryA(m_parser.parseQuery(
            QString("crate: %1 crate: %2").arg(searchTermA, searchTermB),
            QString()));

    // locations for test tracks
    const QString kTrackALocationTest(getTestFile(QStringLiteral("-jpg.mp3")));
    const QString kTrackBLocationTest(getTestFile(QStringLiteral("-png.mp3")));

    // Create new crates and add them to the collection
    Crate testCrateA;
    testCrateA.setName(searchTermA);
    CrateId testCrateAId;
    internalCollection()->insertCrate(testCrateA, &testCrateAId);
    Crate testCrateB;
    testCrateB.setName(searchTermB);
    CrateId testCrateBId;
    internalCollection()->insertCrate(testCrateB, &testCrateBId);

    // Add the tracks in the collection
    TrackId trackAId = addTrackToCollection(kTrackALocationTest);
    TrackPointer pTrackA(Track::newDummy(kTrackALocationTest, trackAId));
    TrackId trackBId = addTrackToCollection(kTrackBLocationTest);
    TrackPointer pTrackB(Track::newDummy(kTrackBLocationTest, trackBId));

    // Add trackA and trackB to crate A
    QList<TrackId> trackIdsA;
    trackIdsA << trackAId << trackBId;
    internalCollection()->addCrateTracks(testCrateAId, trackIdsA);

    // Add trackA to crate B
    QList<TrackId> trackIdsB;
    trackIdsB << trackAId;
    internalCollection()->addCrateTracks(testCrateBId, trackIdsB);

    EXPECT_TRUE(pQueryA->match(pTrackA));
    EXPECT_FALSE(pQueryA->match(pTrackB));

    EXPECT_STREQ(
                 qPrintable("(" + m_crateFilterQuery.arg(searchTermAEsc) +
                            ") AND (" + m_crateFilterQuery.arg(searchTermB) + ")"),
                 qPrintable(pQueryA->toSql()));

    // parse again to test negation
    auto pQueryB(m_parser.parseQuery(
            QString("crate: %1 -crate: %2").arg(searchTermA, searchTermB),
            QString()));

    EXPECT_FALSE(pQueryB->match(pTrackA));
    EXPECT_TRUE(pQueryB->match(pTrackB));

    EXPECT_STREQ(
                 qPrintable("(" + m_crateFilterQuery.arg(searchTermAEsc) +
                            ") AND (NOT (" + m_crateFilterQuery.arg(searchTermB) + "))"),
                 qPrintable(pQueryB->toSql()));
}

TEST_F(SearchQueryParserTest, SplitQueryIntoWords) {
    QStringList rv = SearchQueryParser::splitQueryIntoWords(QString("a test b"));
    QStringList ex = QStringList() << "a"
                                   << "test"
                                   << "b";
    qDebug() << rv << ex;
    EXPECT_EQ(rv, ex);

    QStringList rv2 = SearchQueryParser::splitQueryIntoWords(QString("a \"test ' b\" x"));
    QStringList ex2 = QStringList() << "a"
                                    << "\"test ' b\""
                                    << "x";
    qDebug() << rv2 << ex2;
    EXPECT_EQ(rv2, ex2);

    QStringList rv3 = SearchQueryParser::splitQueryIntoWords(QString("a x"));
    QStringList ex3 = QStringList() << "a"
                                    << "x";
    qDebug() << rv3 << ex3;
    EXPECT_EQ(rv3, ex3);

    QStringList rv4 = SearchQueryParser::splitQueryIntoWords(
            QString("a crate:x title:\"S p A C e\" ~key:2m"));
    QStringList ex4 = QStringList() << "a"
                                    << "crate:x"
                                    << "title:\"S p A C e\""
                                    << "~key:2m";
    qDebug() << rv4 << ex4;
    EXPECT_EQ(rv4, ex4);
}

TEST_F(SearchQueryParserTest, QueryIsLessSpecific) {
    // Generate a file name for the temporary file
    EXPECT_TRUE(SearchQueryParser::queryIsLessSpecific(
            QStringLiteral("searchme"),
            QStringLiteral("searchm")));

    EXPECT_TRUE(SearchQueryParser::queryIsLessSpecific(
            QStringLiteral("A B C"),
            QStringLiteral("A C")));

    EXPECT_FALSE(SearchQueryParser::queryIsLessSpecific(
            QStringLiteral("A B C"),
            QStringLiteral("A D C")));

    EXPECT_TRUE(SearchQueryParser::queryIsLessSpecific(
            QStringLiteral("A D C"),
            QStringLiteral("A D C ")));

    EXPECT_TRUE(SearchQueryParser::queryIsLessSpecific(
            QStringLiteral("A D  C "),
            QStringLiteral("A D C")));

    EXPECT_FALSE(SearchQueryParser::queryIsLessSpecific(
            QStringLiteral("A B  C"),
            QStringLiteral("A D C")));

    EXPECT_TRUE(SearchQueryParser::queryIsLessSpecific(
            QStringLiteral("A D C"),
            QStringLiteral("A D C ")));

    EXPECT_TRUE(SearchQueryParser::queryIsLessSpecific(
            QStringLiteral("A D  C "),
            QStringLiteral("A D C")));

    EXPECT_FALSE(SearchQueryParser::queryIsLessSpecific(
            QStringLiteral("A B  C"),
            QStringLiteral("A D C")));

    EXPECT_TRUE(SearchQueryParser::queryIsLessSpecific(
            QStringLiteral("Abba1 Abba2 Abb"),
            QStringLiteral("Abba1 Abba Abb")));

    EXPECT_FALSE(SearchQueryParser::queryIsLessSpecific(
            QStringLiteral("Abba1 Abba2 Abb"),
            QStringLiteral("Abba1 Aba Abb")));

    EXPECT_TRUE(SearchQueryParser::queryIsLessSpecific(
            QStringLiteral("Abba1"),
            QLatin1String("")));

    EXPECT_TRUE(SearchQueryParser::queryIsLessSpecific(
            QStringLiteral("Abba1"),
            QStringLiteral("bba")));

    EXPECT_TRUE(SearchQueryParser::queryIsLessSpecific(
            QStringLiteral("crate:abc"),
            QStringLiteral("crate:ab")));

    EXPECT_FALSE(SearchQueryParser::queryIsLessSpecific(
            QStringLiteral("crate:\"a b c\""),
            QStringLiteral("crate:\"a c\"")));

    EXPECT_FALSE(SearchQueryParser::queryIsLessSpecific(
            QStringLiteral("-crate:\"a b c\""),
            QStringLiteral("crate:\"a b c\"")));

    EXPECT_FALSE(SearchQueryParser::queryIsLessSpecific(
            QStringLiteral("-crate:\"a b c\""),
            QStringLiteral("crate:\"a b c\"")));
}

TEST_F(SearchQueryParserTest, EmptyOrOperator) {
    auto pQuery = m_parser.parseQuery("|", QString());

    // An empty OR query matches no tracks.
    TrackPointer pTrack = Track::newTemporary();
    EXPECT_FALSE(pQuery->match(pTrack));
}

TEST_F(SearchQueryParserTest, EmptySpelledOutOrOperator) {
    auto pQuery = m_parser.parseQuery("OR", QString());

    // An empty OR query matches no tracks.
    TrackPointer pTrack = Track::newTemporary();
    EXPECT_FALSE(pQuery->match(pTrack));
}

TEST_F(SearchQueryParserTest, PrefixedSpelledOutOrOperator) {
    m_parser.setSearchColumns({"title"});

    // 'OR' needs to have a boundary on the left to be parsed as an operator
    auto pQuery = m_parser.parseQuery("aOR", QString());

    TrackPointer pTrackA = newTestTrack();
    pTrackA->setTitle("aOR");
    EXPECT_TRUE(pQuery->match(pTrackA));

    TrackPointer pTrackB = newTestTrack();
    pTrackB->setTitle("a");
    EXPECT_FALSE(pQuery->match(pTrackB));
}

TEST_F(SearchQueryParserTest, SuffixedSpelledOutOrOperator) {
    m_parser.setSearchColumns({"title"});

    // 'OR' needs to have a boundary on the right to be parsed as an operator
    auto pQuery = m_parser.parseQuery("ORa", QString());

    TrackPointer pTrackA = newTestTrack();
    pTrackA->setTitle("ORa");
    EXPECT_TRUE(pQuery->match(pTrackA));

    TrackPointer pTrackB = newTestTrack();
    pTrackB->setTitle("a");
    EXPECT_FALSE(pQuery->match(pTrackB));
}

TEST_F(SearchQueryParserTest, LowercaseOr) {
    m_parser.setSearchColumns({"title"});

    // Lowercase 'or' is not parsed as an operator and treated literally instead
    auto pQuery = m_parser.parseQuery("or", QString());

    TrackPointer pTrackA = newTestTrack();
    pTrackA->setTitle("or");
    EXPECT_TRUE(pQuery->match(pTrackA));

    TrackPointer pTrackB = newTestTrack();
    pTrackB->setTitle("and");
    EXPECT_FALSE(pQuery->match(pTrackB));

    TrackPointer pTrackC = newTestTrack();
    pTrackC->setTitle("OR");
    EXPECT_TRUE(pQuery->match(pTrackC));
}

TEST_F(SearchQueryParserTest, QuotedOr) {
    m_parser.setSearchColumns({"title"});

    // Quoted uppercase 'OR' is treated literally too.
    auto pQuery = m_parser.parseQuery("\"OR\"", QString());

    TrackPointer pTrackA = newTestTrack();
    pTrackA->setTitle("or");
    EXPECT_TRUE(pQuery->match(pTrackA));

    TrackPointer pTrackB = newTestTrack();
    pTrackB->setTitle("and");
    EXPECT_FALSE(pQuery->match(pTrackB));

    TrackPointer pTrackC = newTestTrack();
    pTrackC->setTitle("OR");
    EXPECT_TRUE(pQuery->match(pTrackC));
}

TEST_F(SearchQueryParserTest, DurationSearchWithOrOperator) {
    // Query is intentionally "misformatted" to ensure whitespace-invariance
    auto pQuery = m_parser.parseQuery("duration:<39|duration:>=2:00", QString());

    TrackPointer pTrackA = newTestTrack();
    pTrackA->setDuration(39);
    EXPECT_FALSE(pQuery->match(pTrackA));

    TrackPointer pTrackB = newTestTrack();
    pTrackB->setDuration(38);
    EXPECT_TRUE(pQuery->match(pTrackB));

    TrackPointer pTrackC = newTestTrack();
    pTrackC->setDuration(120);
    EXPECT_TRUE(pQuery->match(pTrackC));

    TrackPointer pTrackD = newTestTrack();
    pTrackD->setDuration(119);
    EXPECT_FALSE(pQuery->match(pTrackD));
}

TEST_F(SearchQueryParserTest, MultiWayOrOperator) {
    m_parser.setSearchColumns({"title", "album", "comment"});

    auto pQuery = m_parser.parseQuery("house|  funk | big room", QString());

    TrackPointer pTrackA = newTestTrack();
    pTrackA->setComment("tech house");
    EXPECT_TRUE(pQuery->match(pTrackA));

    TrackPointer pTrackB = newTestTrack();
    pTrackB->setTitle("The Funk, the Whole Funk, and Nothing but the Funk");
    EXPECT_TRUE(pQuery->match(pTrackB));

    TrackPointer pTrackC = newTestTrack();
    pTrackC->setAlbum("Big room anthems vol. 1");
    EXPECT_TRUE(pQuery->match(pTrackC));

    TrackPointer pTrackD = newTestTrack();
    pTrackD->setAlbum("homework");
    EXPECT_FALSE(pQuery->match(pTrackD));

    TrackPointer pTrackE = newTestTrack();
    pTrackE->setAlbum("housework");
    EXPECT_TRUE(pQuery->match(pTrackE));

    TrackPointer pTrackF = newTestTrack();
    pTrackF->setAlbum("small room");
    EXPECT_FALSE(pQuery->match(pTrackF));

    TrackPointer pTrackG = newTestTrack();
    pTrackG->setAlbum("big   room");
    EXPECT_TRUE(pQuery->match(pTrackG));

    TrackPointer pTrackH = newTestTrack();
    pTrackH->setTitle("big");
    EXPECT_FALSE(pQuery->match(pTrackH));

    TrackPointer pTrackI = newTestTrack();
    pTrackI->setTitle("big");
    pTrackI->setComment("Room");
    EXPECT_TRUE(pQuery->match(pTrackI));
}

TEST_F(SearchQueryParserTest, QuotedOrOperator) {
    m_parser.setSearchColumns({"title", "comment"});

    auto pQuery = m_parser.parseQuery("title:\"a | contrived|example\" house | techno", QString());

    TrackPointer pTrackA = newTestTrack();
    pTrackA->setTitle("a");
    EXPECT_FALSE(pQuery->match(pTrackA));

    TrackPointer pTrackB = newTestTrack();
    pTrackB->setTitle("a  contrived example");
    EXPECT_FALSE(pQuery->match(pTrackB));

    TrackPointer pTrackC = newTestTrack();
    pTrackC->setTitle("a | contrived|example");
    EXPECT_FALSE(pQuery->match(pTrackC));

    TrackPointer pTrackD = newTestTrack();
    pTrackD->setTitle("a | contrived|example");
    pTrackD->setComment("house");
    EXPECT_TRUE(pQuery->match(pTrackD));

    TrackPointer pTrackE = newTestTrack();
    pTrackE->setTitle("house");
    EXPECT_FALSE(pQuery->match(pTrackE));

    TrackPointer pTrackF = newTestTrack();
    pTrackF->setTitle("techno");
    EXPECT_TRUE(pQuery->match(pTrackF));

    TrackPointer pTrackG = newTestTrack();
    pTrackG->setTitle("a contrived|example");
    pTrackG->setComment("house");
    EXPECT_FALSE(pQuery->match(pTrackG));

    TrackPointer pTrackH = newTestTrack();
    pTrackH->setTitle("a  | contrived|example");
    pTrackH->setComment("house");
    EXPECT_FALSE(pQuery->match(pTrackH));

    TrackPointer pTrackI = newTestTrack();
    pTrackI->setTitle("a | contrived|example and more");
    pTrackI->setComment("house");
    EXPECT_TRUE(pQuery->match(pTrackI));
}

// andy-custom CP131: cue rules for cue-based smart playlists.
namespace {
TrackPointer newCueRuleTrack(const QString& location) {
    TrackPointer pTrack(Track::newDummy(
            QDir::temp().filePath(location), TrackId()));
    pTrack->setAudioProperties(mixxx::audio::ChannelCount(2),
            mixxx::audio::SampleRate(44100),
            mixxx::audio::Bitrate(320),
            mixxx::Duration::fromSeconds(300));
    pTrack->trySetBpm(120.0);
    return pTrack;
}
// 120 BPM @ 44.1 kHz: one beat = 22050 frames
constexpr double kFramesPerBeat = 22050.0;
const mixxx::RgbColor kYellow(0xF8D200);
const mixxx::RgbColor kGreen(0x32BE44);
const mixxx::RgbColor kOrange(0xFF8000);
} // namespace

TEST_F(SearchQueryParserTest, CueRuleParsing) {
    CueRuleFilterNode::Rule rule;
    EXPECT_TRUE(CueRuleFilterNode::parseRule("none", &rule));
    EXPECT_EQ(CueRuleFilterNode::Rule::None, rule);
    EXPECT_TRUE(CueRuleFilterNode::parseRule("Tagged", &rule));
    EXPECT_EQ(CueRuleFilterNode::Rule::Any, rule);
    EXPECT_TRUE(CueRuleFilterNode::parseRule("proper", &rule));
    EXPECT_EQ(CueRuleFilterNode::Rule::Proper, rule);
    EXPECT_TRUE(CueRuleFilterNode::parseRule("longloop", &rule));
    EXPECT_EQ(CueRuleFilterNode::Rule::LongLoop, rule);
    EXPECT_FALSE(CueRuleFilterNode::parseRule("bogus", &rule));

    EXPECT_TRUE(m_parser.parseQuery("cues:proper", QString())->toSql().contains("FROM cues"));
    // negation and OR groups work like every other filter
    const QString toTag = m_parser.parseQuery(
                                          "comment:SSSSS -cues:proper | comment:AAAAA -cues:proper",
                                          QString())
                                  ->toSql();
    EXPECT_TRUE(toTag.contains("NOT (id IN (SELECT track_id FROM cues")) << qPrintable(toTag);
    EXPECT_TRUE(toTag.contains(" OR ")) << qPrintable(toTag);
    // unknown rule = plain text search, no cue SQL
    EXPECT_FALSE(m_parser.parseQuery("cues:bogus", QString())->toSql().contains("FROM cues"));
}

TEST_F(SearchQueryParserTest, CueRuleMatch) {
    auto none = m_parser.parseQuery("cues:none", QString());
    auto any = m_parser.parseQuery("cues:any", QString());
    auto proper = m_parser.parseQuery("cues:proper", QString());
    auto longLoop = m_parser.parseQuery("cues:longloop", QString());

    // Only the slot-less remembered loop (orange) -> still untagged.
    TrackPointer pEmpty = newCueRuleTrack("empty.mp3");
    pEmpty->createAndAddCue(mixxx::CueType::Loop,
            Cue::kNoHotCue,
            mixxx::audio::FramePos(0),
            mixxx::audio::FramePos(200 * kFramesPerBeat),
            kOrange);
    EXPECT_TRUE(none->match(pEmpty));
    EXPECT_FALSE(any->match(pEmpty));
    EXPECT_FALSE(longLoop->match(pEmpty)); // slot-less long loop ignored

    // Green loop + 1 yellow -> tagged, not proper.
    TrackPointer pHalf = newCueRuleTrack("half.mp3");
    pHalf->createAndAddCue(mixxx::CueType::Loop,
            0,
            mixxx::audio::FramePos(0),
            mixxx::audio::FramePos(32 * kFramesPerBeat),
            kGreen);
    pHalf->createAndAddCue(mixxx::CueType::HotCue,
            2,
            mixxx::audio::FramePos(64 * kFramesPerBeat),
            mixxx::audio::kInvalidFramePos,
            kYellow);
    EXPECT_FALSE(none->match(pHalf));
    EXPECT_TRUE(any->match(pHalf));
    EXPECT_FALSE(proper->match(pHalf));
    EXPECT_FALSE(longLoop->match(pHalf));

    // + second yellow -> proper. + a 129-beat loop on a pad -> long loop.
    pHalf->createAndAddCue(mixxx::CueType::HotCue,
            3,
            mixxx::audio::FramePos(96 * kFramesPerBeat),
            mixxx::audio::kInvalidFramePos,
            kYellow);
    EXPECT_TRUE(proper->match(pHalf));
    pHalf->createAndAddCue(mixxx::CueType::Loop,
            7,
            mixxx::audio::FramePos(100 * kFramesPerBeat),
            mixxx::audio::FramePos(229 * kFramesPerBeat),
            kOrange);
    EXPECT_TRUE(longLoop->match(pHalf));

    // Two yellows but the loop is orange -> not proper; exactly 128 beats -> not long.
    TrackPointer pNoGreen = newCueRuleTrack("nogreen.mp3");
    pNoGreen->createAndAddCue(mixxx::CueType::HotCue,
            0,
            mixxx::audio::FramePos(0),
            mixxx::audio::kInvalidFramePos,
            kYellow);
    pNoGreen->createAndAddCue(mixxx::CueType::HotCue,
            1,
            mixxx::audio::FramePos(kFramesPerBeat),
            mixxx::audio::kInvalidFramePos,
            kYellow);
    pNoGreen->createAndAddCue(mixxx::CueType::Loop,
            6,
            mixxx::audio::FramePos(0),
            mixxx::audio::FramePos(128 * kFramesPerBeat),
            kOrange);
    EXPECT_FALSE(proper->match(pNoGreen));
    EXPECT_FALSE(longLoop->match(pNoGreen));
}

// ANDY'S WISH (CP222): "properly tagged" = a green loop + two checked hotcues,
// whatever their colour - marker types have their own colours, and converting
// the old yellow cues must not put every song back on the to-do list. A faded
// (unchecked) hotcue doesn't count.
TEST_F(SearchQueryParserTest, CueRuleProperCountsCheckedHotcuesOfAnyColour) {
    const auto proper = m_parser.parseQuery("cues:proper", QString());
    const TrackPointer pTrack = newCueRuleTrack("anycolour.mp3");
    const auto hotcue = [&pTrack](int slot, mixxx::RgbColor color, const QString& label) {
        const CuePointer pCue = pTrack->createAndAddCue(mixxx::CueType::HotCue,
                slot,
                mixxx::audio::FramePos((slot + 1) * 32 * kFramesPerBeat),
                mixxx::audio::kInvalidFramePos,
                color);
        pCue->setLabel(label);
        return pCue;
    };
    hotcue(1, kOrange, QString());
    const CuePointer pFaded = hotcue(2,
            kYellow,
            mixxx::bargrid::autoMarkerLabel(mixxx::bargrid::MarkerKind::Start, QString()));
    hotcue(3, mixxx::RgbColor(0x42D4F4), mixxx::bargrid::kChorusMarker);
    EXPECT_FALSE(proper->match(pTrack)); // no green loop
    const CuePointer pLoop = pTrack->createAndAddCue(mixxx::CueType::Loop,
            0,
            mixxx::audio::FramePos(0),
            mixxx::audio::FramePos(32 * kFramesPerBeat),
            kGreen);
    EXPECT_TRUE(proper->match(pTrack)); // orange + chorus, both checked

    pTrack->removeCue(pTrack->findHotcueByIndex(1));
    EXPECT_FALSE(proper->match(pTrack)); // one checked + one faded
    pFaded->setLabel(mixxx::bargrid::kStartMarker);
    EXPECT_TRUE(proper->match(pTrack)); // checked now
}

// The same rule as the library runs it: on the cues table.
TEST_F(SearchQueryParserTest, CueRuleProperSqlCountsCheckedHotcuesOfAnyColour) {
    const QString where = m_parser.parseQuery("cues:proper", QString())->toSql();
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(
                QStringLiteral("QSQLITE"), QStringLiteral("cuerule_test"));
        db.setDatabaseName(QStringLiteral(":memory:"));
        ASSERT_TRUE(db.open());
        QSqlQuery query(db);
        ASSERT_TRUE(query.exec(QStringLiteral("CREATE TABLE library (id INTEGER)")));
        ASSERT_TRUE(query.exec(QStringLiteral(
                "CREATE TABLE cues (track_id INTEGER, hotcue INTEGER, type INTEGER, "
                "color INTEGER, label TEXT)")));
        const auto add = [&query](int track, int slot, int type, int color, const QVariant& label) {
            query.prepare(QStringLiteral("INSERT INTO cues VALUES (?,?,?,?,?)"));
            for (const QVariant& value :
                    {QVariant(track), QVariant(slot), QVariant(type), QVariant(color), label}) {
                query.addBindValue(value);
            }
            return query.exec();
        };
        for (int track = 1; track <= 4; ++track) {
            ASSERT_TRUE(query.exec(QStringLiteral("INSERT INTO library VALUES (%1)").arg(track)));
            if (track != 4) {
                ASSERT_TRUE(add(track, 0, 4, 0x32BE44, QString("")));
            }
        }
        const QString faded = mixxx::bargrid::autoMarkerLabel(
                mixxx::bargrid::MarkerKind::Start, QString());
        // 1: orange without a label + chorus = proper
        ASSERT_TRUE(add(1, 1, 1, 0xFF8000, QVariant()));
        ASSERT_TRUE(add(1, 2, 1, 0xF8D200, mixxx::bargrid::kChorusMarker));
        // 2: two yellow ones, one of them faded = not proper
        ASSERT_TRUE(add(2, 1, 1, 0xF8D200, QString("")));
        ASSERT_TRUE(add(2, 2, 1, 0xF8D200, faded));
        // 3: two yellow ones, as before = proper
        ASSERT_TRUE(add(3, 1, 1, 0xF8D200, QString("")));
        ASSERT_TRUE(add(3, 2, 1, 0xF8D200, QString("x")));
        // 4: no green loop
        ASSERT_TRUE(add(4, 1, 1, 0xFF8000, QString("")));
        ASSERT_TRUE(add(4, 2, 1, 0xFF8000, QString("")));
        ASSERT_TRUE(query.exec(
                QStringLiteral("SELECT id FROM library WHERE %1 ORDER BY id").arg(where)))
                << qPrintable(where);
        QList<int> found;
        while (query.next()) {
            found.append(query.value(0).toInt());
        }
        EXPECT_EQ((QList<int>{1, 3}), found);
    }
    QSqlDatabase::removeDatabase(QStringLiteral("cuerule_test"));
}

// andy-custom CP144 (IDEA-24): cues:antiloop = a saved loop on a pad whose
// label carries the CP142 anti-loop marker.
TEST_F(SearchQueryParserTest, CueRuleAntiLoop) {
    CueRuleFilterNode::Rule rule;
    EXPECT_TRUE(CueRuleFilterNode::parseRule("antiloop", &rule));
    EXPECT_EQ(CueRuleFilterNode::Rule::AntiLoop, rule);
    EXPECT_TRUE(CueRuleFilterNode::parseRule("anti-loop", &rule));
    EXPECT_EQ(CueRuleFilterNode::Rule::AntiLoop, rule);
    auto anti = m_parser.parseQuery("cues:antiloop", QString());
    const QString sql = anti->toSql();
    EXPECT_TRUE(sql.contains(QStringLiteral("type=4"))) << qPrintable(sql);
    EXPECT_TRUE(sql.contains(andyantiloop::kMarker)) << qPrintable(sql);
    EXPECT_TRUE(sql.contains(andyantiloop::kLegacyMarker)) << qPrintable(sql); // CP146

    TrackPointer pPlain = newCueRuleTrack("plain.mp3");
    CuePointer pLoop = pPlain->createAndAddCue(mixxx::CueType::Loop,
            0,
            mixxx::audio::FramePos(0),
            mixxx::audio::FramePos(32 * kFramesPerBeat),
            kGreen);
    EXPECT_FALSE(anti->match(pPlain));
    // a hotcue (not a loop) with the marker does not count
    CuePointer pHot = pPlain->createAndAddCue(mixxx::CueType::HotCue,
            1,
            mixxx::audio::FramePos(64 * kFramesPerBeat),
            mixxx::audio::kInvalidFramePos,
            kYellow);
    pHot->setLabel(andyantiloop::markedLabel(QStringLiteral("x")));
    EXPECT_FALSE(anti->match(pPlain));
    andyantiloop::setAntiLoop(pLoop.get(), true);
    EXPECT_TRUE(anti->match(pPlain));
    andyantiloop::setAntiLoop(pLoop.get(), false);
    EXPECT_FALSE(anti->match(pPlain));
}

// andy-custom CP138 (IDEA-20): energy range search
TEST_F(SearchQueryParserTest, EnergyRange) {
    EXPECT_EQ(nullptr, EnergyFilterNode::parse("7"));
    EXPECT_EQ(nullptr, EnergyFilterNode::parse("77+"));
    EXPECT_EQ(nullptr, EnergyFilterNode::parse("+7"));
    EXPECT_NE(nullptr, EnergyFilterNode::parse("7+"));
    EXPECT_NE(nullptr, EnergyFilterNode::parse("4-"));
    EXPECT_NE(nullptr, EnergyFilterNode::parse("5-7!"));

    auto newTrack = [](const QString& grouping) {
        TrackPointer pTrack(Track::newDummy(
                QDir::temp().filePath(QStringLiteral("e.mp3")), TrackId()));
        pTrack->setGrouping(grouping);
        return pTrack;
    };
    const auto lobster = QString::fromUcs4(U"\U0001F99E");
    TrackPointer pHand8 = newTrack(QStringLiteral("88888 high energy"));
    TrackPointer pInferred7 = newTrack(QStringLiteral("777") + lobster + QStringLiteral("energy"));
    TrackPointer pBoth = newTrack(QStringLiteral("888") + lobster +
            QStringLiteral("energy, 44444 low energy"));
    TrackPointer pNone = newTrack(QStringLiteral("party"));

    auto up7 = m_parser.parseQuery("7+", QString());
    EXPECT_TRUE(up7->match(pHand8));
    EXPECT_TRUE(up7->match(pInferred7));
    EXPECT_FALSE(up7->match(pBoth)); // hand rating 4 wins over inferred 8
    EXPECT_FALSE(up7->match(pNone));

    auto up7Hand = m_parser.parseQuery("7+!", QString());
    EXPECT_TRUE(up7Hand->match(pHand8));
    EXPECT_FALSE(up7Hand->match(pInferred7));

    auto down4 = m_parser.parseQuery("4-", QString());
    EXPECT_TRUE(down4->match(pBoth));
    EXPECT_FALSE(down4->match(pHand8));

    auto range = m_parser.parseQuery("6-7", QString());
    EXPECT_TRUE(range->match(pInferred7));
    EXPECT_FALSE(range->match(pHand8));

    auto negated = m_parser.parseQuery("-7+", QString());
    EXPECT_FALSE(negated->match(pHand8));
    EXPECT_TRUE(negated->match(pBoth));

    const QString sql = m_parser.parseQuery("7+", QString())->toSql();
    EXPECT_TRUE(sql.contains("grouping LIKE '%77777%'")) << qPrintable(sql);
    EXPECT_TRUE(sql.contains(QStringLiteral("grouping LIKE '%999") + lobster + "energy%'"))
            << qPrintable(sql);
    qInfo().noquote() << "ENERGY_SQL" << sql;
}

// andy-custom CP167 (IDEA-29 step 6): bars:<rule> smart-playlist rules.
TEST_F(SearchQueryParserTest, BarRuleParsingAndMatch) {
    auto todo = m_parser.parseQuery("bars:keytodo", QString());
    auto marker = m_parser.parseQuery("bar:KeyMarker", QString());
    auto notTodo = m_parser.parseQuery("-bars:keytodo", QString());
    // bogus rule = not a bar rule (that would be "0" without a store): plain text search
    const QString bogusSql = m_parser.parseQuery("bars:bogus", QString())->toSql();
    EXPECT_NE(QStringLiteral("0"), bogusSql);

    TrackPointer pTrack = newCueRuleTrack("keychange.mp3");
    pTrack->setComment(QStringLiteral("Zouk, Keychange!"));
    EXPECT_TRUE(todo->match(pTrack));
    EXPECT_FALSE(marker->match(pTrack));
    EXPECT_FALSE(notTodo->match(pTrack));

    CuePointer pCue = pTrack->createAndAddCue(mixxx::CueType::HotCue,
            2,
            mixxx::audio::FramePos(64 * kFramesPerBeat),
            mixxx::audio::kInvalidFramePos,
            kYellow);
    ASSERT_TRUE(mixxx::bargrid::setMarker(pCue.get(),
            mixxx::bargrid::MarkerKind::KeyChange,
            kYellow));
    EXPECT_FALSE(todo->match(pTrack));
    EXPECT_TRUE(marker->match(pTrack));
    EXPECT_TRUE(notTodo->match(pTrack));
}
