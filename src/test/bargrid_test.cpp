#include <cmath>
#include <QSet>
#include <QVariant>
#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QSignalSpy>
#include <QSqlError>
#include <QSqlQuery>

#include "database/mixxxdb.h"
#include "library/bargrid/bargridstore.h"
#include "library/searchquery.h"
#include "test/mixxxdbtest.h"
#include "track/bargrid.h"
#include "track/track.h"
#include "waveform/renderers/beatgridthinning.h"

// andy-custom (IDEA-29/32/33): bar grid with ONEs - counting, defaults, fingerprint, table.

using namespace mixxx;
using namespace mixxx::bargrid;

namespace {

constexpr auto kSampleRate = audio::SampleRate(48000);
constexpr double kFirst = 1000.0;      // first marker (frames)
constexpr double kBeatFrames = 24000.0; // 120 BPM at 48 kHz

BeatsPointer grid(double first = kFirst) {
    return Beats::fromConstTempo(kSampleRate, audio::FramePos(first), Bpm(120.0));
}

double beatPos(long long index) {
    return kFirst + kBeatFrames * static_cast<double>(index);
}

CuePointer cue(int hotcue, double frame, const QString& label = QString(),
        CueType type = CueType::HotCue) {
    return CuePointer(new Cue(DbId(QVariant(1)),
            type,
            audio::FramePos(frame),
            type == CueType::Loop ? kBeatFrames * 4 : 0.0,
            hotcue,
            label,
            RgbColor(0x00FF00)));
}

std::vector<int> beatsInBar(const BarCounter& counter, long long from, long long to) {
    std::vector<int> out;
    for (long long i = from; i <= to; ++i) {
        out.push_back(counter.at(i).beatInBar);
    }
    return out;
}

TrackPointer newTrack() {
    TrackPointer pTrack(Track::newTemporary());
    pTrack->setAudioProperties(audio::ChannelCount(2),
            kSampleRate,
            audio::Bitrate(),
            mixxx::Duration::fromSeconds(180));
    return pTrack;
}

class BarGridStoreTest : public MixxxDbTest {
  protected:
    BarGridStoreTest()
            : MixxxDbTest(true) {
        EXPECT_TRUE(MixxxDb::initDatabaseSchema(dbConnection()));
    }

    QStringList officialSchema() const {
        QSqlQuery query(dbConnection());
        EXPECT_TRUE(query.exec(QStringLiteral(
                "SELECT type || '|' || name || '|' || IFNULL(sql, '') FROM sqlite_master "
                "WHERE name NOT LIKE 'andy_%' ORDER BY type, name")));
        QStringList out;
        while (query.next()) {
            out << query.value(0).toString();
        }
        return out;
    }

    QString settingsSchemaVersion() const {
        QSqlQuery query(dbConnection());
        EXPECT_TRUE(query.exec(QStringLiteral(
                "SELECT value FROM settings WHERE name = 'mixxx.schema.version'")));
        return query.next() ? query.value(0).toString() : QString();
    }

    TrackId addLibraryRow(int id) {
        QSqlQuery query(dbConnection());
        EXPECT_TRUE(query.exec(QStringLiteral(
                "INSERT INTO library (id, artist, title, bpm) VALUES (%1, 'a', 't', 120)")
                                       .arg(id)));
        return TrackId(QVariant(id));
    }
};

} // namespace

TEST(BarGridTest, CountsForwardFromOneAndBackwardsBeforeIt) {
    const BarCounter counter({8});
    EXPECT_EQ((std::vector<int>{0, 1, 2, 3, 0, 1, 2, 3, 0}), beatsInBar(counter, 8, 16));
    // before the ONE: backwards, so beat 7 is a "4", beat 4 a ONE
    EXPECT_EQ((std::vector<int>{0, 1, 2, 3, 0, 1, 2, 3}), beatsInBar(counter, 0, 7));
    EXPECT_EQ(3, counter.at(-1).beatInBar);
    EXPECT_EQ(-3, counter.at(-1).bar);
    EXPECT_EQ(-1, counter.at(4).bar);
    EXPECT_EQ(0, counter.at(8).bar);
    EXPECT_EQ(2, counter.at(17).bar);
    EXPECT_FALSE(counter.isIrregular());
}

TEST(BarGridTest, EveryOneRestartsTheCount) {
    // A 2-beat bar: ONE at 0, next ONE at 6 (bar 2 has only two beats).
    const BarCounter counter({6, 0});
    EXPECT_EQ((std::vector<int>{0, 1, 2, 3, 0, 1, 0, 1, 2, 3, 0}), beatsInBar(counter, 0, 10));
    EXPECT_EQ(0, counter.at(6).bar);
    EXPECT_TRUE(counter.isIrregular());
    EXPECT_EQ((std::vector<long long>{0, 6}), counter.ones());
}

TEST(BarGridTest, RedundantOnesFourBeatsApartAreRegular) {
    EXPECT_FALSE(BarCounter({0, 16, 4, 16}).isIrregular());
    EXPECT_TRUE(BarCounter({0, 16, 19}).isIrregular());
    EXPECT_TRUE(BarCounter().isEmpty());
    EXPECT_EQ(-1, BarCounter().at(3).beatInBar);
}

TEST(BarGridTest, BeatIndexSnapsToTheNearestBeat) {
    const BeatsPointer pBeats = grid();
    EXPECT_EQ(0, beatIndexOf(*pBeats, audio::FramePos(kFirst)));
    EXPECT_EQ(3, beatIndexOf(*pBeats, audio::FramePos(beatPos(3) + 5000)));
    EXPECT_EQ(4, beatIndexOf(*pBeats, audio::FramePos(beatPos(3) + 15000)));
    EXPECT_EQ(-1, beatIndexOf(*pBeats, audio::FramePos(beatPos(-1) + 100)));
    EXPECT_EQ(40, beatIndexOf(*pBeats, audio::FramePos(beatPos(40))));
}

TEST(BarGridTest, BeatIndexOnABeatMap) {
    // Two markers: 4 beats of 24000 frames, then 30000-frame beats.
    const std::vector<BeatMarker> markers{BeatMarker(audio::FramePos(1000), 4)};
    const BeatsPointer pBeats = Beats::fromBeatMarkers(
            kSampleRate, markers, audio::FramePos(97000), Bpm(96.0));
    ASSERT_TRUE(pBeats);
    EXPECT_EQ(4, beatIndexOf(*pBeats, audio::FramePos(97000)));
    EXPECT_EQ(6, beatIndexOf(*pBeats, audio::FramePos(97000 + 2 * 30000 + 1000)));
}

TEST(BarGridTest, MarkerKinds) {
    EXPECT_EQ(MarkerKind::One, markerKindOf(kOneMarker + QStringLiteral(" drop")));
    EXPECT_EQ(MarkerKind::KeyChange, markerKindOf(kKeyChangeMarker));
    EXPECT_EQ(MarkerKind::TempoChange, markerKindOf(kTempoChangeMarker + QStringLiteral("x")));
    EXPECT_EQ(MarkerKind::None, markerKindOf(QStringLiteral("Intro")));
    EXPECT_EQ(kKeyChangeMarker, markerOf(MarkerKind::KeyChange));
}

TEST(BarGridTest, WaltzTagsMeanNoOnes) {
    EXPECT_TRUE(hasNoOnesTag(QStringLiteral("Fusion, Waltz, 261016")));
    EXPECT_TRUE(hasNoOnesTag(QStringLiteral("waltzy")));
    EXPECT_TRUE(hasNoOnesTag(QString::fromUtf8("Kizomba,\xF0\x9F\xA6\x9E" "beatWaltz")));
    EXPECT_FALSE(hasNoOnesTag(QStringLiteral("Waltzing Matilda, Swingy")));
    EXPECT_FALSE(hasNoOnesTag(QString::fromUtf8("\xF0\x9F\xA6\x9E" "beatFour")));
    EXPECT_FALSE(hasNoOnesTag(QString()));

    const BeatsPointer pBeats = grid();
    const Resolved byTag = resolve(nullptr, {}, QStringLiteral("Waltz"), pBeats);
    EXPECT_EQ(Mode::NoOnes, byTag.mode);
    EXPECT_TRUE(byTag.modeFromTag);
    EXPECT_TRUE(byTag.ones.isEmpty());
    EXPECT_TRUE(BarCounter::fromResolved(*pBeats, byTag).isEmpty());
    // A row (Andy decided) beats the tag.
    const Row row;
    const Resolved byRow = resolve(&row, {}, QStringLiteral("Waltz"), pBeats);
    EXPECT_EQ(Mode::Bars, byRow.mode);
    EXPECT_FALSE(byRow.modeFromTag);
    EXPECT_EQ(Source::FirstBeat, byRow.source);
}

TEST(BarGridTest, DefaultOnePrecedence) {
    const BeatsPointer pBeats = grid();
    // nothing → the grid's first marker, assumed
    Resolved r = resolve(nullptr, {}, QString(), pBeats);
    EXPECT_EQ(Source::FirstBeat, r.source);
    EXPECT_TRUE(r.assumed());
    ASSERT_EQ(1, r.ones.size());
    EXPECT_DOUBLE_EQ(kFirst, r.ones.first().value());

    // stored soft ONE beats the first marker
    Row soft;
    soft.ones = {beatPos(2)};
    soft.onesSoft = true;
    r = resolve(&soft, {}, QString(), pBeats);
    EXPECT_EQ(Source::Soft, r.source);
    EXPECT_TRUE(r.assumed());

    // hotcue 1 beats the soft ONE
    r = resolve(&soft, {cue(0, beatPos(5))}, QString(), pBeats);
    EXPECT_EQ(Source::Hotcue1, r.source);
    EXPECT_TRUE(r.assumed());
    EXPECT_DOUBLE_EQ(beatPos(5), r.ones.first().value());

    // hotcue 2 is not a default, flagged hotcue 1 neither (anti-loop / key change)
    r = resolve(nullptr,
            {cue(1, beatPos(7)),
                    cue(0, beatPos(9), QString::fromUtf8("\xF0\x9F\x9A\xAB skip"), CueType::Loop)},
            QString(),
            pBeats);
    EXPECT_EQ(Source::FirstBeat, r.source);
    r = resolve(nullptr, {cue(0, beatPos(9), kKeyChangeMarker)}, QString(), pBeats);
    EXPECT_EQ(Source::FirstBeat, r.source);

    // explicit: table ONEs + ONE-marker hotcues (any slot), hotcue 1 ignored then
    Row explicitRow;
    explicitRow.ones = {beatPos(12)};
    r = resolve(&explicitRow,
            {cue(0, beatPos(5)), cue(6, beatPos(30), kOneMarker)},
            QString(),
            pBeats);
    EXPECT_EQ(Source::Explicit, r.source);
    EXPECT_FALSE(r.assumed());
    const BarCounter counter = BarCounter::fromResolved(*pBeats, r);
    EXPECT_EQ((std::vector<long long>{12, 30}), counter.ones());
    EXPECT_TRUE(counter.isIrregular()); // 18 beats apart

    // no beats → nothing
    r = resolve(nullptr, {cue(0, beatPos(5))}, QString(), BeatsPointer());
    EXPECT_EQ(Source::None, r.source);
    EXPECT_TRUE(r.ones.isEmpty());

    // Not 4/4 row → no ONEs even with a ONE-marker hotcue
    Row noOnes;
    noOnes.mode = Mode::NoOnes;
    r = resolve(&noOnes, {cue(3, beatPos(4), kOneMarker)}, QString(), pBeats);
    EXPECT_EQ(Mode::NoOnes, r.mode);
    EXPECT_TRUE(r.ones.isEmpty());
}

TEST(BarGridTest, ApprovalFollowsTheFingerprint) {
    const BeatsPointer pBeats = grid();
    const QList<CuePointer> cues{cue(0, beatPos(4))};
    const TrackBars before = computeBars(nullptr, cues, QString(), pBeats);
    EXPECT_FALSE(before.approved);
    ASSERT_FALSE(before.sig.isEmpty());
    EXPECT_EQ(before.sig, computeBars(nullptr, cues, QString(), pBeats).sig);

    Row row;
    row.approved = true;
    row.gridSig = before.sig;
    EXPECT_TRUE(computeBars(&row, cues, QString(), pBeats).approved);

    // hotcue 1 (the default ONE) moved by a beat → not approved any more
    EXPECT_FALSE(computeBars(&row, {cue(0, beatPos(5))}, QString(), pBeats).approved);
    // a few frames off the same beat → still the same ONE → still approved
    EXPECT_TRUE(computeBars(&row, {cue(0, beatPos(4) + 300)}, QString(), pBeats).approved);
    // grid moved (translate) → not approved
    EXPECT_FALSE(computeBars(&row, cues, QString(), grid(kFirst + 500)).approved);
    // grid BPM changed → not approved
    const BeatsPointer pFaster =
            Beats::fromConstTempo(kSampleRate, audio::FramePos(kFirst), Bpm(121.0));
    EXPECT_FALSE(computeBars(&row, cues, QString(), pFaster).approved);
    // mode switched → not approved
    Row noOnes = row;
    noOnes.mode = Mode::NoOnes;
    EXPECT_FALSE(computeBars(&noOnes, cues, QString(), pBeats).approved);
    // approved=0 → not approved
    Row removed = row;
    removed.approved = false;
    EXPECT_FALSE(computeBars(&removed, cues, QString(), pBeats).approved);
}

TEST(BarGridTest, CacheRecomputesOnTrackChanges) {
    TrackPointer pTrack = newTrack();
    ASSERT_TRUE(pTrack->trySetBeats(grid()));
    BarsCache cache;
    EXPECT_EQ(Source::FirstBeat, cache.get(pTrack).resolved.source);
    pTrack->createAndAddCue(CueType::HotCue,
            0,
            audio::FramePos(beatPos(6)),
            audio::FramePos());
    const TrackBars& bars = cache.get(pTrack);
    EXPECT_EQ(Source::Hotcue1, bars.resolved.source);
    EXPECT_EQ((std::vector<long long>{6}), bars.counter.ones());
    pTrack->setComment(QStringLiteral("Waltz"));
    EXPECT_EQ(Mode::NoOnes, cache.get(pTrack).resolved.mode);
    EXPECT_EQ(Source::None, cache.get(TrackPointer()).resolved.source);
}

TEST(BarGridTest, OnesJsonRoundtrip) {
    const QList<double> ones{1000.0, 97000.5, 123456789.25};
    EXPECT_EQ(ones, onesFromJson(onesToJson(ones)));
    EXPECT_TRUE(onesFromJson(QStringLiteral("garbage")).isEmpty());
    EXPECT_TRUE(onesFromJson(QStringLiteral("[]")).isEmpty());
}

TEST_F(BarGridStoreTest, TableOnUpstreamDbLeavesOfficialTablesAlone) {
    const QStringList before = officialSchema();
    const QString version = settingsSchemaVersion();
    ASSERT_FALSE(before.isEmpty());
    ASSERT_FALSE(version.isEmpty());
    const TrackId id = addLibraryRow(7);
    {
        Store store(dbConnection());
        EXPECT_EQ(&store, Store::instance());
        Row row;
        row.mode = Mode::Bars;
        row.ones = {1000.0, 97000.0};
        row.approved = true;
        row.gridSig = QStringLiteral("abc");
        const quint64 generation = store.generation();
        ASSERT_TRUE(store.setRow(id, row));
        EXPECT_GT(store.generation(), generation);
        ASSERT_NE(nullptr, store.row(id));
    }
    EXPECT_EQ(nullptr, Store::instance());
    EXPECT_TRUE(ensureTable(dbConnection())); // twice: IF NOT EXISTS, rows kept
    const RowMap rows = loadAll(dbConnection());
    ASSERT_EQ(1, rows.size());
    const Row& row = rows.value(id);
    EXPECT_EQ(Mode::Bars, row.mode);
    EXPECT_EQ((QList<double>{1000.0, 97000.0}), row.ones);
    EXPECT_FALSE(row.onesSoft);
    EXPECT_TRUE(row.approved);
    EXPECT_EQ(QStringLiteral("abc"), row.gridSig);
    EXPECT_EQ(before, officialSchema());
    EXPECT_EQ(version, settingsSchemaVersion());
}

TEST_F(BarGridStoreTest, OrphansRemovedAndRowsDeleted) {
    const TrackId kept = addLibraryRow(3);
    Row row;
    row.mode = Mode::NoOnes;
    ASSERT_TRUE(ensureTable(dbConnection()));
    ASSERT_TRUE(storeRow(dbConnection(), kept, row, QDateTime::currentDateTime()));
    ASSERT_TRUE(storeRow(dbConnection(), TrackId(QVariant(99)), row, QDateTime::currentDateTime()));
    Store store(dbConnection()); // removes the orphan (track 99 is not in library)
    EXPECT_NE(nullptr, store.row(kept));
    EXPECT_EQ(Mode::NoOnes, store.row(kept)->mode);
    EXPECT_EQ(nullptr, store.row(TrackId(QVariant(99))));
    EXPECT_EQ(1, loadAll(dbConnection()).size());
    ASSERT_TRUE(store.removeRow(kept));
    EXPECT_EQ(nullptr, store.row(kept));
    EXPECT_TRUE(loadAll(dbConnection()).isEmpty());
}

TEST(BarGridTest, ThinningKeepsRealBars) {
    using beatgridthinning::Line;
    beatgridthinning::Plan plan;
    const BarCounter bars({2, 8}); // irregular: 6 beats apart
    plan.pBars = &bars;
    // all beats: the first ONE starts the phrases, every 4th beat after a ONE is a bar
    plan.stride = 1;
    EXPECT_EQ(Line::Phrase, plan.line(2));
    EXPECT_EQ(Line::Beat, plan.line(3));
    EXPECT_EQ(Line::Bar, plan.line(6));
    // CP190 (Andy): a plain ❶ restarts the BARS only - the
    // phrase count runs on (2 = bar 0, 6 = bar 1, 8 = bar 2, 12 = bar 3, 16 = 4)
    EXPECT_EQ(Line::Bar, plan.line(8));
    EXPECT_EQ(Line::Bar, plan.line(12));
    EXPECT_EQ(Line::Phrase, plan.line(16));
    EXPECT_EQ(Line::Bar, plan.line(24));
    EXPECT_EQ(Line::Bar, plan.line(-2)); // before the first ONE: counted backwards
    EXPECT_EQ(Line::Phrase, plan.line(-14));
    // bars: bar + phrase ONEs (8 is a ONE although 4 + 4 from 2 would say 10)
    plan.stride = 4;
    EXPECT_EQ(Line::Bar, plan.line(8));
    EXPECT_EQ(Line::Phrase, plan.line(16));
    EXPECT_EQ(Line::Skip, plan.line(10));
    EXPECT_EQ(Line::Skip, plan.line(7));
    // phrases only (Andy 2026-12-08: beats go first, then bars)
    plan.stride = 16;
    EXPECT_EQ(Line::Phrase, plan.line(16));
    EXPECT_EQ(Line::Phrase, plan.line(32));
    EXPECT_EQ(Line::Skip, plan.line(8));
    EXPECT_EQ(Line::Skip, plan.line(9));
    // a PHRASE marker at 8 restarts the phrase count there
    const BarCounter phrased({2}, {8});
    plan.pBars = &phrased;
    plan.stride = 1;
    EXPECT_EQ(Line::Phrase, plan.line(8));
    EXPECT_EQ(Line::Phrase, plan.line(24));
    EXPECT_EQ(Line::Bar, plan.line(12));
    EXPECT_EQ(Line::Bar, plan.line(2));     // 2 bars before the phrase marker
    EXPECT_EQ(Line::Phrase, plan.line(-6)); // backwards from the first phrase marker
    plan.pBars = &bars;
    // further out: nothing
    plan.stride = 0;
    EXPECT_EQ(Line::Skip, plan.line(8));
    // no bars: the old behaviour, counted from the first marker
    plan.pBars = nullptr;
    plan.stride = 4;
    EXPECT_EQ(Line::Beat, plan.line(8));
    EXPECT_EQ(Line::Beat, plan.line(-4));
    EXPECT_EQ(Line::Skip, plan.line(2));
    plan.stride = 16;
    EXPECT_EQ(Line::Beat, plan.line(32));
    EXPECT_EQ(Line::Skip, plan.line(8));
    plan.stride = 1;
    EXPECT_EQ(Line::Beat, plan.line(3));
}

TEST(BarGridTest, PhraseOnesEverySixteenBeats) {
    const BarCounter counter({4, 36}); // 32 beats apart: phrases stay regular
    EXPECT_TRUE(counter.at(4).isPhraseOne());
    EXPECT_FALSE(counter.at(8).isPhraseOne());
    EXPECT_TRUE(counter.at(8).isOne());
    EXPECT_TRUE(counter.at(20).isPhraseOne());
    EXPECT_TRUE(counter.at(-12).isPhraseOne()); // backwards from the first ONE
    EXPECT_FALSE(counter.at(0).isPhraseOne());
    EXPECT_FALSE(counter.isIrregular());
    EXPECT_FALSE(counter.isPhraseIrregular());
    // CP190: plain ONEs 8 beats apart don't touch the phrases ...
    const BarCounter plainOnes({0, 24});
    EXPECT_FALSE(plainOnes.isIrregular());
    EXPECT_FALSE(plainOnes.isPhraseIrregular());
    // ... PHRASE markers 8 beats apart: bars fine, phrases break
    const BarCounter shifted({}, {0, 24});
    EXPECT_FALSE(shifted.isIrregular());
    EXPECT_TRUE(shifted.isPhraseIrregular());
    EXPECT_EQ((std::vector<long long>{0, 24}), shifted.ones()); // phrase markers are ONEs
    // 6 beats apart: both break
    const BarCounter broken({0, 6});
    EXPECT_TRUE(broken.isIrregular());
    EXPECT_TRUE(broken.isPhraseIrregular());
}

TEST(BarGridTest, ZoomLevelsBeatsThenBarsThenPhrasesThenNothing) {
    using beatgridthinning::strideFor;
    EXPECT_EQ(1, strideFor(40.0));
    EXPECT_EQ(1, strideFor(beatgridthinning::kMinBeatSpacingPx));
    // beats too close → bars (+ phrases)
    EXPECT_EQ(4, strideFor(10.0));
    EXPECT_EQ(4, strideFor(beatgridthinning::kMinBarSpacingPx / 4));
    // bars too close too → phrases only
    EXPECT_EQ(16, strideFor(4.0));
    EXPECT_EQ(16, strideFor(beatgridthinning::kMinBarSpacingPx / 16));
    // phrases too close → no lines at all
    EXPECT_EQ(0, strideFor(1.0));
    EXPECT_EQ(0, strideFor(0.5));
}

TEST(BarGridTest, LineColoursPhraseBrightestThenBarsThenBeats) {
    using beatgridthinning::lineColors;
    EXPECT_EQ(QColor(0xFF, 0xFF, 0xFF), beatgridthinning::kDefaultBarColor);
    const QColor greyed = beatgridthinning::greyedBeatColor(QColor(0xFF, 0xFF, 0xFF));
    EXPECT_LT(greyed.value(), 0xFF);
    EXPECT_GT(greyed.value(), 0x80);
    EXPECT_LT(beatgridthinning::greyedBeatAlpha(1.f), 1.f);
    EXPECT_FLOAT_EQ(1.f, beatgridthinning::barAlpha(1.f));
    EXPECT_GT(beatgridthinning::barAlpha(0.5f), 0.5f);

    const QColor beat(0xFF, 0xFF, 0xFF);
    const QColor white = beatgridthinning::kDefaultBarColor;
    const QColor orange = beatgridthinning::kDefaultBarIrregularColor;
    // regular: phrase white + most opaque, bar in between, beat greyest
    auto c = lineColors(beat, white, orange, 0.8f, true, false, false);
    EXPECT_EQ(white.rgb(), c.phrase.rgb());
    EXPECT_GT(c.phrase.alphaF(), c.bar.alphaF());
    EXPECT_GT(c.bar.alphaF(), c.beat.alphaF());
    EXPECT_GT(c.bar.lightness(), c.beat.lightness());
    EXPECT_LT(c.bar.lightness(), c.phrase.lightness());
    // phrases break, bars fine: only the phrase lines orange
    c = lineColors(beat, white, orange, 0.8f, true, false, true);
    EXPECT_EQ(orange.rgb(), c.phrase.rgb());
    EXPECT_EQ(c.bar.blue(), c.bar.red()); // still grey
    // bars break too: the bar lines turn orange-ish as well
    c = lineColors(beat, white, orange, 0.8f, true, true, true);
    EXPECT_EQ(orange.rgb(), c.phrase.rgb());
    EXPECT_GT(c.bar.red(), c.bar.blue());
    // plain grid (no ONEs): the skin beat colour, as before
    c = lineColors(QColor(0x99, 0x99, 0x99), white, orange, 0.5f, false, false, false);
    EXPECT_EQ(QColor(0x99, 0x99, 0x99).rgb(), c.beat.rgb());
    EXPECT_NEAR(0.5, c.beat.alphaF(), 0.001);
}

// ---- step 3 (IDEA-29): setting ONEs ----

TEST(BarGridTest, MarkerLabelsAndFlagging) {
    EXPECT_EQ(QStringLiteral("Drop"), plainLabel(kOneMarker + QStringLiteral(" Drop")));
    EXPECT_EQ(QStringLiteral("Drop"), plainLabel(QStringLiteral("Drop")));
    EXPECT_EQ(kKeyChangeMarker, markedLabel(MarkerKind::KeyChange, QString()));
    EXPECT_EQ(kTempoChangeMarker + QStringLiteral(" Bridge"),
            markedLabel(MarkerKind::TempoChange, QStringLiteral("Bridge")));
    EXPECT_EQ(QStringLiteral("x"), markedLabel(MarkerKind::None, QStringLiteral("x")));

    const CuePointer pCue = cue(2, beatPos(8), QStringLiteral("Drop"));
    ASSERT_TRUE(setMarker(pCue.get(), MarkerKind::One, RgbColor(0x0000FF)));
    EXPECT_EQ(kOneMarker + QStringLiteral(" Drop"), pCue->getLabel());
    EXPECT_EQ(kOneColor, pCue->getColor()); // A4: ONE = cyan
    // switching kind replaces the symbol, no double markers
    ASSERT_TRUE(setMarker(pCue.get(), MarkerKind::KeyChange, RgbColor(0x0000FF)));
    EXPECT_EQ(kKeyChangeMarker + QStringLiteral(" Drop"), pCue->getLabel());
    // un-flag: label back, red replaced by the given colour
    ASSERT_TRUE(setMarker(pCue.get(), MarkerKind::None, RgbColor(0x0000FF)));
    EXPECT_EQ(QStringLiteral("Drop"), pCue->getLabel());
    EXPECT_EQ(RgbColor(0x0000FF), pCue->getColor());

    // loops can't be markers
    const CuePointer pLoop = cue(3, beatPos(8), QStringLiteral("L"), CueType::Loop);
    EXPECT_FALSE(setMarker(pLoop.get(), MarkerKind::One, RgbColor(0x0000FF)));
    EXPECT_EQ(QStringLiteral("L"), pLoop->getLabel());
    // ... and a loop that still carries the symbol doesn't count as a ONE
    const Resolved r = resolve(nullptr,
            {cue(3, beatPos(8), kOneMarker, CueType::Loop)},
            QString(),
            grid());
    EXPECT_EQ(Source::FirstBeat, r.source);
}

TEST(BarGridTest, OneMarkerRedOnlyWhenItRestartsTheCount) {
    // Andy 2026-12-06: a ❶ ONE that lands a multiple of 4
    // beats after the previous ONE keeps the normal colour; red only when off.
    // CP190 (Andy, replaces the CP188 phrase rule): a plain ❶
    // may sit on any bar of a phrase - red only when it is off the BAR grid.
    const BeatsPointer pBeats = grid();
    const CuePointer first = cue(1, beatPos(2), kOneMarker);      // first ONE
    const CuePointer onCount = cue(2, beatPos(34), kOneMarker);   // 32 after 2
    const CuePointer bar3 = cue(7, beatPos(42), kOneMarker);      // 8 after 34: fine now
    const CuePointer off = cue(3, beatPos(48), kOneMarker);       // 6 after 42
    const CuePointer afterOff = cue(4, beatPos(64), kOneMarker);  // 16 after 48
    const CuePointer key = cue(5, beatPos(70), kKeyChangeMarker);
    const CuePointer plain = cue(6, beatPos(73));
    for (const CuePointer& c : {first, onCount, bar3, off, afterOff, key}) {
        c->setColor(kMarkerColor); // freshly flagged = red
    }
    const QList<CuePointer> cues{first, onCount, bar3, off, afterOff, key, plain};
    Resolved resolved = resolve(nullptr, cues, QString(), pBeats);
    const BarCounter counter = BarCounter::fromResolved(*pBeats, resolved);
    EXPECT_FALSE(counter.restartsCount(42));
    EXPECT_FALSE(counter.breaksPhrase(42)); // not a phrase marker
    EXPECT_TRUE(counter.restartsCount(48));
    const auto normal = [](int hotcue) { return RgbColor(0x000100 * hotcue); };
    EXPECT_EQ(4, applyOneMarkerColours(cues, *pBeats, counter, normal));
    EXPECT_EQ(RgbColor(0x000100), first->getColor());
    EXPECT_EQ(RgbColor(0x000200), onCount->getColor());
    EXPECT_EQ(RgbColor(0x000700), bar3->getColor());
    EXPECT_EQ(kMarkerColor, off->getColor());
    EXPECT_EQ(RgbColor(0x000400), afterOff->getColor());
    EXPECT_EQ(kMarkerColor, key->getColor()); // 🔑/⏱ always red
    EXPECT_EQ(RgbColor(0x00FF00), plain->getColor());
    // idempotent: nothing left to change
    EXPECT_EQ(0, applyOneMarkerColours(cues, *pBeats, counter, normal));
    // a custom colour on an on-count ONE is kept; moving the off ONE onto the
    // bar count turns it normal, moving an on-count one off turns it red
    onCount->setColor(RgbColor(0x123456));
    off->setStartPosition(audio::FramePos(beatPos(50)));      // 8 after 42
    afterOff->setStartPosition(audio::FramePos(beatPos(61))); // 11 after 50: off the bars
    resolved = resolve(nullptr, cues, QString(), pBeats);
    const BarCounter moved = BarCounter::fromResolved(*pBeats, resolved);
    EXPECT_EQ(2, applyOneMarkerColours(cues, *pBeats, moved, normal));
    EXPECT_EQ(RgbColor(0x123456), onCount->getColor());
    EXPECT_EQ(RgbColor(0x000300), off->getColor());
    EXPECT_EQ(kMarkerColor, afterOff->getColor());
}

TEST(BarGridTest, PhraseMarkersAreOnesAndCountThePhrases) {
    // CP190 (Andy): Ⓟ = the ONE of a phrase AND of a bar;
    // Ⓒ chorus and Ⓢ start are phrase markers too. Energy markers (Andy
    // 2026-12-09): so are Ⓓ Ⓥ ↗ ↘ by default; ⊘ switches that off.
    EXPECT_TRUE(isOneKind(MarkerKind::Chorus));
    EXPECT_TRUE(isPhraseKind(MarkerKind::Start));
    EXPECT_FALSE(isPhraseKind(MarkerKind::One));
    EXPECT_TRUE(isPhraseKind(MarkerKind::Drop));
    EXPECT_TRUE(isPhraseKind(MarkerKind::VocalStart));
    EXPECT_TRUE(isPhraseKind(MarkerKind::EnergyUp));
    EXPECT_TRUE(isPhraseKind(MarkerKind::EnergyDown));
    EXPECT_FALSE(isOneKind(MarkerKind::NoPhrase));
    EXPECT_FALSE(isOneKind(MarkerKind::Alert));
    const BeatsPointer pBeats = grid();
    const CuePointer phrase = cue(1, beatPos(2), kPhraseMarker);
    const CuePointer one = cue(2, beatPos(10), kOneMarker);      // bar 3 of the phrase: fine
    const CuePointer chorus = cue(3, beatPos(18), kChorusMarker); // 16 after 2: fine
    const CuePointer start = cue(4, beatPos(26), kStartMarker);   // 8 after 18: phrase broken
    const CuePointer offBar = cue(5, beatPos(43), kPhraseMarker); // 17 after 26: bars broken
    const CuePointer drop = cue(6, beatPos(49), kDropMarker + kNoPhraseMarker); // ⊘: no grid meaning
    for (const CuePointer& c : {phrase, one, chorus, start, offBar}) {
        c->setColor(kMarkerColor);
    }
    drop->setColor(kDropColor);
    const QList<CuePointer> cues{phrase, one, chorus, start, offBar, drop};
    Resolved resolved = resolve(nullptr, cues, QString(), pBeats);
    EXPECT_EQ(Source::Explicit, resolved.source);
    EXPECT_EQ(5, resolved.ones.size()); // not the drop
    EXPECT_EQ(4, resolved.phraseOnes.size());
    const BarCounter counter = BarCounter::fromResolved(*pBeats, resolved);
    EXPECT_TRUE(counter.at(2).isPhraseOne());
    EXPECT_TRUE(counter.at(10).isOne());
    EXPECT_FALSE(counter.at(10).isPhraseOne());
    EXPECT_TRUE(counter.at(18).isPhraseOne());
    EXPECT_TRUE(counter.at(26).isPhraseOne()); // the start marker restarts the phrase
    EXPECT_FALSE(counter.at(34).isPhraseOne());
    EXPECT_TRUE(counter.at(43).isPhraseOne());
    EXPECT_FALSE(counter.at(49).isOne()); // the drop isn't a ONE
    EXPECT_FALSE(counter.breaksPhrase(2));
    EXPECT_FALSE(counter.breaksPhrase(10)); // ❶: not a phrase marker
    EXPECT_FALSE(counter.breaksPhrase(18));
    EXPECT_TRUE(counter.breaksPhrase(26));
    EXPECT_TRUE(counter.breaksPhrase(43));
    EXPECT_TRUE(counter.isPhraseIrregular());
    const auto normal = [](int) { return kOneColor; };
    EXPECT_EQ(3, applyOneMarkerColours(cues, *pBeats, counter, normal));
    EXPECT_EQ(kPhraseColor, phrase->getColor());
    EXPECT_EQ(kOneColor, one->getColor());
    EXPECT_EQ(kStartChorusColor, chorus->getColor());
    EXPECT_EQ(kMarkerColor, start->getColor());
    EXPECT_EQ(kMarkerColor, offBar->getColor());
    EXPECT_EQ(kDropColor, drop->getColor());
    // the start marker onto the phrase count (16 after the chorus) → its colour again
    start->setStartPosition(audio::FramePos(beatPos(34)));
    resolved = resolve(nullptr, cues, QString(), pBeats);
    const BarCounter moved = BarCounter::fromResolved(*pBeats, resolved);
    EXPECT_FALSE(moved.breaksPhrase(34));
    EXPECT_EQ(1, applyOneMarkerColours(cues, *pBeats, moved, normal));
    EXPECT_EQ(kStartColor, start->getColor());
    // a loop's ONE can be any ONE-level marker
    const CuePointer loop = cue(7, beatPos(16), QString(), CueType::Loop);
    loop->setStartAndEndPosition(audio::FramePos(beatPos(16)), audio::FramePos(beatPos(24)));
    EXPECT_EQ(audio::FramePos(beatPos(18)), loopEntryPosition(*loop, cues));
    // a chorus on hotcue 1 is explicit, not the "hotcue 1" default
    const CuePointer only = cue(1, beatPos(6), kChorusMarker);
    const Resolved single = resolve(nullptr, {only}, QString(), pBeats);
    EXPECT_EQ(Source::Explicit, single.source);
    EXPECT_EQ(1, single.phraseOnes.size());
}

// ---- A4 marker types (Andy 2026-12-07) ----

TEST(BarGridTest, A4MarkerTypes) {
    const struct {
        MarkerKind kind;
        int key;
        RgbColor color;
    } kinds[] = {
            {MarkerKind::One, Qt::Key_Down, kOneColor}, // M1: arrow down = downbeat
            {MarkerKind::KeyChange, Qt::Key_K, kMarkerColor},
            {MarkerKind::TempoChange, Qt::Key_T, kMarkerColor},
            // Energy markers (Andy 2026-12-09): ONE + start pink, drop = voice purple
            {MarkerKind::Start, Qt::Key_S, RgbColor(0xFCA6D7)},
            {MarkerKind::Chorus, Qt::Key_C, RgbColor(0xF8D200)},
            {MarkerKind::Phrase, Qt::Key_1, RgbColor(0xFCA6D7)}, // M1: 1 = ONE
            {MarkerKind::Drop, Qt::Key_D, RgbColor(0xAF00CC)},
            {MarkerKind::VocalStart, Qt::Key_V, RgbColor(0xAF00CC)},
            {MarkerKind::Alert, Qt::Key_W, RgbColor(0xC50A08)},
            {MarkerKind::EnergyUp, Qt::Key_Up, RgbColor(0x32BE44)},
            {MarkerKind::EnergyDown, Qt::Key_Right, RgbColor(0x0044FF)},
    };
    QSet<QString> symbols;
    for (const auto& k : kinds) {
        const QString symbol = markerOf(k.kind);
        EXPECT_FALSE(symbol.isEmpty());
        symbols.insert(symbol);
        EXPECT_EQ(k.kind, markerKindOf(markedLabel(k.kind, QStringLiteral("x"))));
        EXPECT_EQ(QStringLiteral("x"), plainLabel(markedLabel(k.kind, QStringLiteral("x"))));
        EXPECT_EQ(k.kind, markerKindForKey(k.key));
        EXPECT_EQ(k.color, markerColor(k.kind));
        EXPECT_FALSE(markerName(k.kind).isEmpty());
        const CuePointer pCue = cue(4, beatPos(8), QStringLiteral("sync"));
        ASSERT_TRUE(setMarker(pCue.get(), k.kind, kNoTypeColor));
        EXPECT_EQ(k.color, pCue->getColor());
        ASSERT_TRUE(setMarker(pCue.get(), MarkerKind::None, kNoTypeColor));
        EXPECT_EQ(QStringLiteral("sync"), pCue->getLabel());
        EXPECT_EQ(kNoTypeColor, pCue->getColor());
    }
    // ⊘ is no type of its own: N, no colour, never set alone
    symbols.insert(markerOf(MarkerKind::NoPhrase));
    EXPECT_EQ(MarkerKind::NoPhrase, markerKindForKey(Qt::Key_N));
    EXPECT_FALSE(markerColor(MarkerKind::NoPhrase).has_value());
    EXPECT_FALSE(setMarker(cue(4, beatPos(8), QString()).get(), MarkerKind::NoPhrase, kNoTypeColor));
    EXPECT_EQ(kMarkerKindCount, symbols.size()); // all distinct
    // M1: P (ONE's key before M1) stays a silent alias for ONE
    EXPECT_EQ(MarkerKind::Phrase, markerKindForKey(Qt::Key_P));
    // his existing labels are not markers (no plain-letter symbols)
    for (const char* label : {"sync", "skip64", "smooth over", "Chorus", "Drop", "-8x4", "W"}) {
        EXPECT_EQ(MarkerKind::None, markerKindOf(QString::fromUtf8(label))) << label;
    }
    EXPECT_EQ(MarkerKind::None, markerKindForKey(Qt::Key_X));
    EXPECT_EQ(MarkerKind::None, markerKindForKey(Qt::Key_Return));
    EXPECT_FALSE(markerColor(MarkerKind::None).has_value());
    // a hand-picked colour survives un-flagging
    const CuePointer pCue = cue(4, beatPos(8), QString());
    setMarker(pCue.get(), MarkerKind::Drop, kNoTypeColor);
    pCue->setColor(RgbColor(0x123456));
    setMarker(pCue.get(), MarkerKind::None, kNoTypeColor);
    EXPECT_EQ(RgbColor(0x123456), pCue->getColor());
}

TEST(BarGridTest, N4SeveralTypesOnOneCue) {
    // Andy + CP190: red > drop > chorus > start > phrase > ONE > vocal start
    const QString label = kVocalStartMarker + kOneMarker + kTempoChangeMarker + QStringLiteral(" x");
    EXPECT_EQ(QList<MarkerKind>({MarkerKind::TempoChange, MarkerKind::VocalStart, MarkerKind::One}),
            markerKindsOf(label));
    EXPECT_EQ(MarkerKind::TempoChange, markerKindOf(label));
    EXPECT_TRUE(hasMarkerKind(label, MarkerKind::One));
    EXPECT_FALSE(hasMarkerKind(label, MarkerKind::Drop));
    EXPECT_EQ(QStringLiteral("x"), plainLabel(label));
    EXPECT_EQ(MarkerKind::KeyChange, changeKindOf(kOneMarker + kKeyChangeMarker));
    EXPECT_EQ(MarkerKind::VocalStart,
            markerKindOf(kPhraseMarker + kVocalStartMarker)); // 2026-12-09: voice > phrase
    EXPECT_EQ(MarkerKind::Chorus, markerKindOf(kStartMarker + kChorusMarker));
    EXPECT_EQ(MarkerKind::Drop, markerKindOf(kChorusMarker + kDropMarker));
    EXPECT_EQ(kTempoChangeMarker + kOneMarker + QStringLiteral(" y"),
            markedLabel({MarkerKind::One, MarkerKind::TempoChange}, QStringLiteral("y")));
    EXPECT_EQ(MarkerKind::Chorus, markerKindOf(kOneMarker + kChorusMarker)); // CP190
    EXPECT_EQ(MarkerKind::Phrase, markerKindOf(kOneMarker + kPhraseMarker));
    // toggles: ❶ + Ⓟ → just Ⓟ (CP190: the stronger type implies the weaker)
    const CuePointer pCue = cue(2, beatPos(8), QStringLiteral("y"));
    ASSERT_TRUE(toggleMarker(pCue.get(), MarkerKind::One, kNoTypeColor));
    EXPECT_EQ(kOneColor, pCue->getColor());
    ASSERT_TRUE(toggleMarker(pCue.get(), MarkerKind::Phrase, kNoTypeColor));
    EXPECT_EQ(kPhraseMarker + QStringLiteral(" y"), pCue->getLabel());
    EXPECT_EQ(kPhraseColor, pCue->getColor());
    // ... + Ⓒ → just Ⓒ (yellow), still a ONE and a phrase
    ASSERT_TRUE(toggleMarker(pCue.get(), MarkerKind::Chorus, kNoTypeColor));
    EXPECT_EQ(kChorusMarker + QStringLiteral(" y"), pCue->getLabel());
    EXPECT_EQ(kStartChorusColor, pCue->getColor());
    EXPECT_TRUE(marksOne(pCue->getLabel()));
    EXPECT_TRUE(marksPhrase(pCue->getLabel()));
    // ❶ on a chorus adds nothing (implied)
    ASSERT_TRUE(toggleMarker(pCue.get(), MarkerKind::One, kNoTypeColor));
    EXPECT_EQ(kChorusMarker + QStringLiteral(" y"), pCue->getLabel());
    // + tempo change = red, still a ONE
    ASSERT_TRUE(toggleMarker(pCue.get(), MarkerKind::TempoChange, kNoTypeColor));
    EXPECT_EQ(kMarkerColor, pCue->getColor());
    EXPECT_TRUE(marksOne(pCue->getLabel()));
    // all removed: plain cue, colour back
    toggleMarker(pCue.get(), MarkerKind::TempoChange, kNoTypeColor);
    toggleMarker(pCue.get(), MarkerKind::Chorus, kNoTypeColor);
    EXPECT_EQ(QStringLiteral("y"), pCue->getLabel());
    EXPECT_EQ(kNoTypeColor, pCue->getColor());
    // an unchecked auto marker that gets a type more stays unchecked
    const CuePointer pAuto = cue(5, beatPos(8), autoMarkerLabel(MarkerKind::TempoChange, "1>2"));
    ASSERT_TRUE(toggleMarker(pAuto.get(), MarkerKind::One, kNoTypeColor));
    EXPECT_TRUE(pAuto->getLabel().startsWith(kUncheckedMark));
    EXPECT_EQ(QList<MarkerKind>({MarkerKind::TempoChange, MarkerKind::One}),
            markerKindsOf(pAuto->getLabel()));
    EXPECT_EQ(QStringLiteral("1>2"), plainLabel(pAuto->getLabel()));
}

// IDEA-39 (Andy 2026-12-09): Tagging mode types a new cue by its pad.
TEST(BarGridTest, Idea39TaggingPadKinds) {
    EXPECT_EQ(MarkerKind::Start, taggingPadKind(0));
    EXPECT_EQ(MarkerKind::Phrase, taggingPadKind(1));
    EXPECT_EQ(MarkerKind::Phrase, taggingPadKind(2));
    EXPECT_EQ(MarkerKind::Chorus, taggingPadKind(3));
    EXPECT_EQ(MarkerKind::Chorus, taggingPadKind(4));
    EXPECT_EQ(MarkerKind::Chorus, taggingPadKind(5));
    EXPECT_EQ(MarkerKind::Phrase, taggingPadKind(6));
    EXPECT_EQ(MarkerKind::Phrase, taggingPadKind(7));
    for (int i = 8; i < 16; ++i) {
        EXPECT_EQ(MarkerKind::None, taggingPadKind(i)) << i;
        EXPECT_FALSE(taggingPadSafeLoop(i)) << i;
    }
    for (int i = 0; i < 8; ++i) {
        EXPECT_TRUE(taggingPadSafeLoop(i)) << i;
    }
    EXPECT_EQ(MarkerKind::None, taggingPadKind(-1));
    // Start has the ONE colour, the chorus stays yellow
    EXPECT_EQ(kPhraseColor, markerColor(MarkerKind::Start));
    EXPECT_EQ(kStartChorusColor, markerColor(MarkerKind::Chorus));
}

// IDEA-39: a letter on a pad-typed cue replaces the pad's type.
TEST(BarGridTest, Idea39TypeKeyReplacesThePadType) {
    const CuePointer pCue = cue(4, beatPos(8), markedLabel(MarkerKind::Chorus, QString()));
    EXPECT_EQ(TypeKeyResult::Typed,
            applyTypeKey(pCue.get(), Qt::Key_1, kNoTypeColor, /*replaceTypes*/ true));
    EXPECT_EQ(QList<MarkerKind>({MarkerKind::Phrase}), markerKindsOf(pCue->getLabel()));
    EXPECT_EQ(kPhraseColor, pCue->getColor());
    // the same letter as the pad's type keeps it (no toggle-off)
    EXPECT_EQ(TypeKeyResult::Typed,
            applyTypeKey(pCue.get(), Qt::Key_1, kNoTypeColor, /*replaceTypes*/ true));
    EXPECT_EQ(QList<MarkerKind>({MarkerKind::Phrase}), markerKindsOf(pCue->getLabel()));
}

TEST(BarGridTest, A4TypeKeys) {
    const CuePointer pCue = cue(2, beatPos(8), QStringLiteral("sync"));
    EXPECT_EQ(TypeKeyResult::Typed, applyTypeKey(pCue.get(), Qt::Key_C, kNoTypeColor));
    EXPECT_EQ(kChorusMarker + QStringLiteral(" sync"), pCue->getLabel());
    EXPECT_EQ(kStartChorusColor, pCue->getColor());
    // N4: a second letter ADDS its type (priority order, colour = most important)
    EXPECT_EQ(TypeKeyResult::Typed, applyTypeKey(pCue.get(), Qt::Key_D, kNoTypeColor));
    EXPECT_EQ(kDropMarker + kChorusMarker + QStringLiteral(" sync"), pCue->getLabel());
    EXPECT_EQ(kDropColor, pCue->getColor());
    // ... the same letter again removes it
    EXPECT_EQ(TypeKeyResult::Removed, applyTypeKey(pCue.get(), Qt::Key_C, kNoTypeColor));
    EXPECT_EQ(kDropMarker + QStringLiteral(" sync"), pCue->getLabel());
    EXPECT_EQ(TypeKeyResult::NotHandled, applyTypeKey(pCue.get(), Qt::Key_X, kNoTypeColor));
    EXPECT_EQ(kDropMarker + QStringLiteral(" sync"), pCue->getLabel());
    EXPECT_EQ(TypeKeyResult::Checked, applyTypeKey(pCue.get(), Qt::Key_Return, kNoTypeColor));
    EXPECT_EQ(TypeKeyResult::Checked, applyTypeKey(pCue.get(), Qt::Key_Enter, kNoTypeColor));
    // loops: Enter = safe (green), letters are not for loops
    const CuePointer pLoop = cue(3, beatPos(8), QString(), CueType::Loop);
    pLoop->setColor(kOtherLoopColor);
    EXPECT_EQ(TypeKeyResult::NotHandled, applyTypeKey(pLoop.get(), Qt::Key_C, kNoTypeColor));
    EXPECT_EQ(kOtherLoopColor, pLoop->getColor());
    EXPECT_EQ(TypeKeyResult::SafeLoop, applyTypeKey(pLoop.get(), Qt::Key_Return, kNoTypeColor));
    EXPECT_EQ(kSafeLoopColor, pLoop->getColor());
    EXPECT_EQ(TypeKeyResult::NotHandled, applyTypeKey(nullptr, Qt::Key_C, kNoTypeColor));
}

TEST(BarGridTest, A4LoopEntryIsTheOneInside) {
    CuePointer pLoop = cue(1, beatPos(8), QString(), CueType::Loop);
    pLoop->setStartAndEndPosition(audio::FramePos(beatPos(8)), audio::FramePos(beatPos(24)));
    // no ONE inside → loop start
    EXPECT_EQ(audio::FramePos(beatPos(8)), loopEntryPosition(*pLoop, {pLoop}));
    const QList<CuePointer> cues = {pLoop,
            cue(2, beatPos(4), kOneMarker),                  // before the loop
            cue(3, beatPos(16), kOneMarker),                 // inside (second)
            cue(4, beatPos(12), kOneMarker + QStringLiteral(" x")), // inside (first)
            cue(5, beatPos(10), kDropMarker + kNoPhraseMarker), // inside, ⊘: not a ONE
            cue(6, beatPos(24), kOneMarker)};                // at the end = outside
    EXPECT_EQ(audio::FramePos(beatPos(12)), loopEntryPosition(*pLoop, cues));
    // a ONE exactly on the loop start counts
    EXPECT_EQ(audio::FramePos(beatPos(8)),
            loopEntryPosition(*pLoop, {pLoop, cue(2, beatPos(8), kOneMarker)}));
    // a plain cue isn't a loop: its own position
    const CuePointer pPlain = cue(7, beatPos(30));
    EXPECT_EQ(audio::FramePos(beatPos(30)), loopEntryPosition(*pPlain, cues));
}

// ANDY'S WISH (2026-12-16): "An unapproved marker should not set a one." The auto
// start marker (unchecked) on pad 1 inside a loop must not move where the loop's
// pad starts; once he checks it, it is a ONE like any other.
TEST(BarGridTest, UncheckedStartMarkerIsNotTheOneOfALoop) {
    CuePointer pLoop = cue(3, beatPos(8), QString(), CueType::Loop);
    pLoop->setStartAndEndPosition(audio::FramePos(beatPos(8)), audio::FramePos(beatPos(40)));
    const CuePointer start = cue(1, beatPos(11), uncheckedLabel(kStartMarker));
    EXPECT_EQ(audio::FramePos(beatPos(8)), loopEntryPosition(*pLoop, {pLoop, start}));
    ASSERT_TRUE(setUnchecked(start.get(), false));
    EXPECT_EQ(audio::FramePos(beatPos(11)), loopEntryPosition(*pLoop, {pLoop, start}));
}

TEST(BarGridTest, M1LoopEntryPrefersPhraseLevelMarkers) {
    // Andy 2026-12-09: a ONE / chorus / start inside the loop beats a plain
    // downbeat even when the downbeat comes first; among them the earliest wins.
    CuePointer pLoop = cue(1, beatPos(8), QString(), CueType::Loop);
    pLoop->setStartAndEndPosition(audio::FramePos(beatPos(8)), audio::FramePos(beatPos(40)));
    const CuePointer downbeat = cue(2, beatPos(10), kOneMarker);
    const CuePointer chorus = cue(3, beatPos(24), kChorusMarker);
    const CuePointer one = cue(4, beatPos(16), kPhraseMarker);
    const CuePointer start = cue(5, beatPos(32), kStartMarker);
    EXPECT_EQ(audio::FramePos(beatPos(16)),
            loopEntryPosition(*pLoop, {pLoop, downbeat, chorus, one, start}));
    // no chorus-over-ONE ranking: the earliest phrase-level marker
    EXPECT_EQ(audio::FramePos(beatPos(24)),
            loopEntryPosition(*pLoop, {pLoop, downbeat, start, chorus}));
    // only downbeats inside → the earliest downbeat
    EXPECT_EQ(audio::FramePos(beatPos(10)),
            loopEntryPosition(*pLoop, {pLoop, cue(6, beatPos(20), kOneMarker), downbeat}));
    // a phrase-level marker outside the loop doesn't count
    EXPECT_EQ(audio::FramePos(beatPos(10)),
            loopEntryPosition(*pLoop, {pLoop, downbeat, cue(7, beatPos(40), kPhraseMarker)}));
    // a ⊘ drop is no grid marker → loop start
    EXPECT_EQ(audio::FramePos(beatPos(8)),
            loopEntryPosition(*pLoop, {pLoop, cue(8, beatPos(12), kDropMarker + kNoPhraseMarker)}));
    // energy markers (2026-12-09): a plain drop is a phrase marker → it wins
    EXPECT_EQ(audio::FramePos(beatPos(12)),
            loopEntryPosition(*pLoop, {pLoop, downbeat, cue(8, beatPos(12), kDropMarker)}));
}

TEST(BarGridTest, A4UncheckedCues) {
    const CuePointer pCue = cue(2, beatPos(8), QStringLiteral("sync"));
    EXPECT_FALSE(isUnchecked(*pCue));
    ASSERT_TRUE(setUnchecked(pCue.get(), true));
    EXPECT_EQ(kUncheckedMark + QStringLiteral(" sync"), pCue->getLabel());
    EXPECT_TRUE(isUnchecked(*pCue));
    EXPECT_FALSE(setUnchecked(pCue.get(), true)); // no double mark
    EXPECT_EQ(MarkerKind::None, markerKindOf(pCue->getLabel()));
    // faded only on screen: the stored colour stays
    pCue->setColor(kNoTypeColor);
    EXPECT_EQ(kNoTypeColor, pCue->getColor());
    EXPECT_NE(RgbColor::toQColor(kNoTypeColor), displayColor(*pCue));
    EXPECT_EQ(fadedColor(RgbColor::toQColor(kNoTypeColor)), displayColor(*pCue));
    // Enter in the type window checks it
    EXPECT_EQ(TypeKeyResult::Checked, applyTypeKey(pCue.get(), Qt::Key_Return, kNoTypeColor));
    EXPECT_EQ(QStringLiteral("sync"), pCue->getLabel());
    EXPECT_EQ(RgbColor::toQColor(kNoTypeColor), displayColor(*pCue));
    // a type checks it too, and un-typing doesn't bring the mark back
    setUnchecked(pCue.get(), true);
    applyTypeKey(pCue.get(), Qt::Key_P, kNoTypeColor);
    EXPECT_EQ(kPhraseMarker + QStringLiteral(" sync"), pCue->getLabel());
    EXPECT_FALSE(isUnchecked(*pCue));
    EXPECT_FALSE(setUnchecked(pCue.get(), true)); // typed cues are always checked
    setMarker(pCue.get(), MarkerKind::None, kNoTypeColor);
    EXPECT_EQ(QStringLiteral("sync"), pCue->getLabel());
    // empty label
    const CuePointer pEmpty = cue(3, beatPos(8));
    setUnchecked(pEmpty.get(), true);
    EXPECT_EQ(kUncheckedMark, pEmpty->getLabel());
    setUnchecked(pEmpty.get(), false);
    EXPECT_EQ(QString(), pEmpty->getLabel());
    // loops are never "unchecked" (white/green says it)
    const CuePointer pLoop = cue(4, beatPos(8), kUncheckedMark, CueType::Loop);
    EXPECT_FALSE(isUnchecked(*pLoop));
    EXPECT_FALSE(setUnchecked(pLoop.get(), false));
}

TEST(BarGridTest, A4ConvertOldColourHabits) {
    using CT = CueType;
    const auto plan = [](CT type, RgbColor color, const char* label, bool key = true) {
        return planCueConversion(type, color, QString::fromUtf8(label), key);
    };
    EXPECT_EQ(CueConversion::ToOne, plan(CT::HotCue, kOneColor, ""));
    EXPECT_EQ(CueConversion::ToChecked, plan(CT::HotCue, kOldYellowColor, "sync"));
    EXPECT_EQ(CueConversion::Nothing, plan(CT::HotCue, kNoTypeColor, "-8x4")); // N3: orange stays checked
    EXPECT_EQ(CueConversion::LeftAlone, plan(CT::HotCue, RgbColor(0xAF00CC), ""));
    EXPECT_EQ(CueConversion::ToKeyChange, plan(CT::HotCue, kNoTypeColor, "Keychange"));
    EXPECT_EQ(CueConversion::Nothing, plan(CT::HotCue, kNoTypeColor, "keychange", false));
    // loops (green = safe already, white stays) and done cues: nothing
    EXPECT_EQ(CueConversion::Nothing, plan(CT::Loop, kSafeLoopColor, ""));
    EXPECT_EQ(CueConversion::Nothing, plan(CT::Loop, kOneColor, ""));
    EXPECT_EQ(CueConversion::Nothing, plan(CT::HotCue, kOneColor, "\xE2\x9D\xB6"));
    EXPECT_EQ(CueConversion::Nothing, plan(CT::HotCue, kNoTypeColor, "\xE2\x97\x8C sync"));

    const CuePointer pCyan = cue(1, beatPos(8), QStringLiteral("x"));
    pCyan->setColor(kOneColor);
    EXPECT_TRUE(applyCueConversion(pCyan.get(), CueConversion::ToOne));
    EXPECT_EQ(kOneMarker + QStringLiteral(" x"), pCyan->getLabel());
    EXPECT_EQ(kOneColor, pCyan->getColor());
    EXPECT_FALSE(applyCueConversion(pCyan.get(), CueConversion::ToOne)); // once only
    const CuePointer pYellow = cue(2, beatPos(8), QStringLiteral("sync"));
    pYellow->setColor(kOldYellowColor);
    EXPECT_TRUE(applyCueConversion(pYellow.get(), CueConversion::ToChecked));
    EXPECT_EQ(kNoTypeColor, pYellow->getColor());
    EXPECT_FALSE(isUnchecked(*pYellow));
    EXPECT_EQ(QStringLiteral("sync"), pYellow->getLabel());
    const CuePointer pOrange = cue(3, beatPos(8), QStringLiteral("smooth over"));
    pOrange->setColor(kNoTypeColor);
    EXPECT_FALSE(applyCueConversion(pOrange.get(), CueConversion::ToChecked)); // N3: stays as is
    EXPECT_FALSE(isUnchecked(*pOrange));
    EXPECT_EQ(kNoTypeColor, pOrange->getColor());
    const CuePointer pKey = cue(4, beatPos(8), QStringLiteral("keychange"));
    pKey->setColor(kNoTypeColor);
    EXPECT_TRUE(applyCueConversion(pKey.get(), CueConversion::ToKeyChange));
    EXPECT_EQ(kKeyChangeMarker, pKey->getLabel());
    EXPECT_EQ(kMarkerColor, pKey->getColor());
    // changed since the preview → left alone
    const CuePointer pMoved = cue(5, beatPos(8));
    pMoved->setColor(RgbColor(0x123456));
    EXPECT_FALSE(applyCueConversion(pMoved.get(), CueConversion::ToChecked));
    EXPECT_EQ(QString(), pMoved->getLabel());
}

TEST(BarGridTest, FirstCueBecomesSoftOne) {
    const BeatsPointer pBeats = grid();
    // nothing set → the cue (main cue / hotcue 3) becomes a soft ONE
    Resolved r = resolve(nullptr, {cue(2, beatPos(6))}, QString(), pBeats);
    auto row = rowAfterCueSet(nullptr, r, audio::FramePos(beatPos(6)));
    ASSERT_TRUE(row.has_value());
    EXPECT_TRUE(row->onesSoft);
    EXPECT_FALSE(row->approved);
    EXPECT_EQ(QList<double>{beatPos(6)}, row->ones);
    r = resolve(&*row, {cue(2, beatPos(6))}, QString(), pBeats);
    EXPECT_EQ(Source::Soft, r.source);

    // a second cue later doesn't move it (source is Soft now)
    EXPECT_FALSE(rowAfterCueSet(&*row, r, audio::FramePos(beatPos(9))).has_value());
    // hotcue 1 set → it is the default already, nothing stored
    r = resolve(nullptr, {cue(0, beatPos(4))}, QString(), pBeats);
    EXPECT_FALSE(rowAfterCueSet(nullptr, r, audio::FramePos(beatPos(4))).has_value());
    // explicit ONEs / waltz → nothing
    Row explicitRow;
    explicitRow.ones = {beatPos(12)};
    r = resolve(&explicitRow, {}, QString(), pBeats);
    EXPECT_FALSE(rowAfterCueSet(&explicitRow, r, audio::FramePos(beatPos(3))).has_value());
    r = resolve(nullptr, {}, QStringLiteral("Zouk, Waltz"), pBeats);
    EXPECT_FALSE(rowAfterCueSet(nullptr, r, audio::FramePos(beatPos(3))).has_value());
    // no beats → nothing
    r = resolve(nullptr, {}, QString(), BeatsPointer());
    EXPECT_FALSE(rowAfterCueSet(nullptr, r, audio::FramePos(beatPos(3))).has_value());
}

TEST(BarGridTest, AlignGridHereSetsTheOne) {
    const BeatsPointer pBeats = grid();
    // no ONE yet → explicit ONE at the aligned beat
    Resolved r = resolve(nullptr, {}, QString(), pBeats);
    auto row = rowAfterGridAligned(nullptr, r, audio::FramePos(beatPos(10)));
    ASSERT_TRUE(row.has_value());
    EXPECT_FALSE(row->onesSoft);
    EXPECT_EQ(QList<double>{beatPos(10)}, row->ones);

    // beats the hotcue-1 default and replaces a soft ONE (keeps the approval flag)
    Row soft;
    soft.ones = {beatPos(2)};
    soft.onesSoft = true;
    soft.approved = true;
    r = resolve(&soft, {cue(0, beatPos(5))}, QString(), pBeats);
    ASSERT_EQ(Source::Hotcue1, r.source);
    row = rowAfterGridAligned(&soft, r, audio::FramePos(beatPos(10)));
    ASSERT_TRUE(row.has_value());
    EXPECT_FALSE(row->onesSoft);
    EXPECT_TRUE(row->approved); // the fingerprint decides, not this edit
    r = resolve(&*row, {cue(0, beatPos(5))}, QString(), pBeats);
    EXPECT_EQ(Source::Explicit, r.source);
    EXPECT_DOUBLE_EQ(beatPos(10), r.ones.first().value());

    // explicit ONEs (table or ONE marker) stay as they are; Not 4/4 → nothing
    r = resolve(nullptr, {cue(4, beatPos(20), kOneMarker)}, QString(), pBeats);
    EXPECT_FALSE(rowAfterGridAligned(nullptr, r, audio::FramePos(beatPos(10))).has_value());
    Row noOnes;
    noOnes.mode = Mode::NoOnes;
    r = resolve(&noOnes, {}, QString(), pBeats);
    EXPECT_FALSE(rowAfterGridAligned(&noOnes, r, audio::FramePos(beatPos(10))).has_value());
}

TEST(BarGridTest, SetTheOneHere) {
    const BeatsPointer pBeats = grid();
    // hotcue 1 is the assumed ONE; setting a second ONE mid-song keeps it
    Resolved r = resolve(nullptr, {cue(0, beatPos(4))}, QString(), pBeats);
    // click a bit off the beat → snaps to beat 18
    Row row = rowWithOneSet(nullptr, r, *pBeats, audio::FramePos(beatPos(18) + 3000));
    EXPECT_FALSE(row.onesSoft);
    EXPECT_EQ((QList<double>{beatPos(4), beatPos(18)}), row.ones);
    r = resolve(&row, {cue(0, beatPos(4))}, QString(), pBeats);
    EXPECT_EQ(Source::Explicit, r.source);
    BarCounter counter = BarCounter::fromResolved(*pBeats, r);
    EXPECT_EQ((std::vector<long long>{4, 18}), counter.ones());
    EXPECT_TRUE(counter.isIrregular()); // 14 beats = 3.5 bars
    EXPECT_TRUE(isOneAt(*pBeats, counter, audio::FramePos(beatPos(22))));
    EXPECT_FALSE(isOneAt(*pBeats, counter, audio::FramePos(beatPos(20))));

    // the same beat twice → no duplicate
    const Row again = rowWithOneSet(&row, r, *pBeats, audio::FramePos(beatPos(18) - 2000));
    EXPECT_EQ(row.ones, again.ones);

    // the grid's first beat (fallback) is NOT kept - it was never his
    r = resolve(nullptr, {}, QString(), pBeats);
    row = rowWithOneSet(nullptr, r, *pBeats, audio::FramePos(beatPos(9)));
    EXPECT_EQ(QList<double>{beatPos(9)}, row.ones);

    // a soft ONE is kept as explicit
    Row soft;
    soft.ones = {beatPos(2)};
    soft.onesSoft = true;
    r = resolve(&soft, {}, QString(), pBeats);
    row = rowWithOneSet(&soft, r, *pBeats, audio::FramePos(beatPos(9)));
    EXPECT_FALSE(row.onesSoft);
    EXPECT_EQ((QList<double>{beatPos(2), beatPos(9)}), row.ones);

    // Not 4/4 → back to bars
    Row noOnes;
    noOnes.mode = Mode::NoOnes;
    r = resolve(&noOnes, {}, QString(), pBeats);
    row = rowWithOneSet(&noOnes, r, *pBeats, audio::FramePos(beatPos(9)));
    EXPECT_EQ(Mode::Bars, row.mode);
    EXPECT_EQ(QList<double>{beatPos(9)}, row.ones);
}

TEST(BarGridTest, RemoveThisOne) {
    const BeatsPointer pBeats = grid();
    Row row;
    row.ones = {beatPos(4), beatPos(18)};
    auto removed = rowWithOneRemoved(&row, *pBeats, audio::FramePos(beatPos(18) + 5000));
    ASSERT_TRUE(removed.has_value());
    EXPECT_EQ(QList<double>{beatPos(4)}, removed->ones);
    // no table ONE on that beat → nothing
    EXPECT_FALSE(rowWithOneRemoved(&row, *pBeats, audio::FramePos(beatPos(8))).has_value());
    // soft / no row → nothing (defaults can't be removed)
    Row soft;
    soft.ones = {beatPos(4)};
    soft.onesSoft = true;
    EXPECT_FALSE(rowWithOneRemoved(&soft, *pBeats, audio::FramePos(beatPos(4))).has_value());
    EXPECT_FALSE(rowWithOneRemoved(nullptr, *pBeats, audio::FramePos(beatPos(4))).has_value());
}

TEST(BarGridTest, NotFourFourToggleKeepsTheOnes) {
    Row row;
    row.ones = {beatPos(4)};
    row.approved = true;
    const Row off = rowWithMode(&row, Mode::NoOnes);
    EXPECT_EQ(Mode::NoOnes, off.mode);
    EXPECT_EQ(row.ones, off.ones);
    const Row on = rowWithMode(&off, Mode::Bars);
    EXPECT_EQ(Mode::Bars, on.mode);
    EXPECT_EQ(row.ones, on.ones);
    // no row on a waltz-tagged song: a Bars row overrides the tag
    const Row overrideTag = rowWithMode(nullptr, Mode::Bars);
    const Resolved r = resolve(&overrideTag, {}, QStringLiteral("Waltz"), grid());
    EXPECT_EQ(Mode::Bars, r.mode);
    EXPECT_EQ(Source::FirstBeat, r.source);
}

// ---- step 4 (IDEA-29): grid approval ----

TEST(BarGridTest, ApprovalIsOneLevelAndDropsOnAnyChange) {
    BeatsPointer pBeats = grid();
    QList<CuePointer> cues{cue(0, beatPos(4))}; // hotcue 1 = assumed ONE
    TrackBars bars = computeBars(nullptr, cues, QString(), pBeats);
    EXPECT_FALSE(bars.approved);
    auto row = rowApproved(nullptr, bars.resolved, bars.sig);
    ASSERT_TRUE(row.has_value());
    EXPECT_TRUE(row->approved);
    EXPECT_EQ(Mode::Bars, row->mode);
    EXPECT_TRUE(row->ones.isEmpty()); // assumed ONEs stay assumed
    EXPECT_TRUE(computeBars(&*row, cues, QString(), pBeats).approved);

    // moving hotcue 1 by a beat → other ONE → unapproved
    EXPECT_FALSE(computeBars(&*row, {cue(0, beatPos(5))}, QString(), pBeats).approved);
    // moving it within the same beat → still approved
    EXPECT_TRUE(computeBars(&*row, {cue(0, beatPos(4) + 500)}, QString(), pBeats).approved);
    // another ONE set → unapproved
    const Row withOne = rowWithOneSet(&*row, bars.resolved, *pBeats, audio::FramePos(beatPos(18)));
    EXPECT_FALSE(computeBars(&withOne, cues, QString(), pBeats).approved);
    // grid moved (re-analysis / translate) → unapproved
    EXPECT_FALSE(computeBars(&*row, cues, QString(), grid(kFirst + 300)).approved);
    // Not 4/4 toggled → unapproved
    const Row noOnes = rowWithMode(&*row, Mode::NoOnes);
    EXPECT_FALSE(computeBars(&noOnes, cues, QString(), pBeats).approved);

    // remove approval
    const auto removed = rowApprovalRemoved(&*row);
    ASSERT_TRUE(removed.has_value());
    EXPECT_FALSE(computeBars(&*removed, cues, QString(), pBeats).approved);
    EXPECT_FALSE(rowApprovalRemoved(&*removed).has_value());
    EXPECT_FALSE(rowApprovalRemoved(nullptr).has_value());
    // no beats → nothing to approve
    const TrackBars noBeats = computeBars(nullptr, cues, QString(), BeatsPointer());
    EXPECT_FALSE(rowApproved(nullptr, noBeats.resolved, noBeats.sig).has_value());
}

TEST(BarGridTest, ApprovingAWaltzKeepsItWithoutOnes) {
    const BeatsPointer pBeats = grid();
    const QString waltz = QStringLiteral("Zouk, Waltzy");
    const TrackBars bars = computeBars(nullptr, {cue(0, beatPos(4))}, waltz, pBeats);
    ASSERT_EQ(Mode::NoOnes, bars.resolved.mode);
    const auto row = rowApproved(nullptr, bars.resolved, bars.sig);
    ASSERT_TRUE(row.has_value());
    EXPECT_EQ(Mode::NoOnes, row->mode); // written, so it stays no-ONEs
    const TrackBars after = computeBars(&*row, {cue(0, beatPos(4))}, waltz, pBeats);
    EXPECT_TRUE(after.approved);
    EXPECT_TRUE(after.counter.isEmpty());
    // the tag removed later doesn't change an approved plain grid
    EXPECT_TRUE(computeBars(&*row, {cue(0, beatPos(4))}, QString(), pBeats).approved);
}

TEST_F(BarGridStoreTest, StoreAppliesOnesModeAndApproval) {
    const TrackId id = addLibraryRow(5);
    Store store(dbConnection());
    ASSERT_EQ(&store, Store::instance());
    TrackPointer pTrack = Track::newDummy(QStringLiteral("/music/x.mp3"), id);
    pTrack->setAudioProperties(audio::ChannelCount(2),
            kSampleRate,
            audio::Bitrate(),
            mixxx::Duration::fromSeconds(180));
    ASSERT_TRUE(pTrack->trySetBeats(grid()));

    // quick way 1: first cue → soft ONE (queued to the store's thread)
    noteCueSet(pTrack, audio::FramePos(beatPos(6)));
    EXPECT_EQ(nullptr, store.row(id)); // not yet: queued
    QCoreApplication::processEvents();
    ASSERT_NE(nullptr, store.row(id));
    EXPECT_TRUE(store.row(id)->onesSoft);
    EXPECT_EQ(Source::Soft, barsForTrack(*pTrack).resolved.source);

    // quick way 2: align beat grid here → explicit ONE there
    noteGridAligned(pTrack, audio::FramePos(beatPos(10)));
    QCoreApplication::processEvents();
    EXPECT_FALSE(store.row(id)->onesSoft);
    EXPECT_EQ(QList<double>{beatPos(10)}, store.row(id)->ones);

    // waveform menu: set + remove a ONE
    EXPECT_TRUE(setOneAt(pTrack, audio::FramePos(beatPos(20) + 1000)));
    EXPECT_EQ((QList<double>{beatPos(10), beatPos(20)}), store.row(id)->ones);
    EXPECT_TRUE(barsForTrack(*pTrack).irregular); // 10 beats apart
    EXPECT_TRUE(removeOneAt(pTrack, audio::FramePos(beatPos(20))));
    EXPECT_FALSE(removeOneAt(pTrack, audio::FramePos(beatPos(20))));
    EXPECT_EQ(QList<double>{beatPos(10)}, store.row(id)->ones);

    // approve: row + fingerprint; survives a reload from the DB
    EXPECT_TRUE(setGridApproved(pTrack, true));
    EXPECT_TRUE(barsForTrack(*pTrack).approved);
    EXPECT_TRUE(loadAll(dbConnection()).value(id).approved);
    // Not 4/4 → unapproved by the fingerprint, ONEs kept
    EXPECT_TRUE(setNoOnes(pTrack, true));
    EXPECT_FALSE(barsForTrack(*pTrack).approved);
    EXPECT_TRUE(setNoOnes(pTrack, false));
    EXPECT_TRUE(barsForTrack(*pTrack).approved); // same grid + ONEs again
    // remove approval
    EXPECT_TRUE(setGridApproved(pTrack, false));
    EXPECT_FALSE(barsForTrack(*pTrack).approved);
    EXPECT_FALSE(setGridApproved(pTrack, false)); // nothing approved any more

    // a track without beats can't be approved
    TrackPointer pNoBeats = Track::newDummy(QStringLiteral("/music/y.mp3"), addLibraryRow(6));
    EXPECT_FALSE(setGridApproved(pNoBeats, true));
}

// ---- step 5 (IDEA-32): warnings + cell tints ----

TEST(BarGridTest, ChangeTagsAreRecognised) {
    const QString lobster = QString::fromUtf8("\xF0\x9F\xA6\x9E");
    EXPECT_TRUE(hasKeyChangeTag(lobster + QStringLiteral("keychange+1+1")));
    EXPECT_TRUE(hasKeyChangeTag(QStringLiteral("zouk, ") + lobster +
            QStringLiteral("keychange+2, slow")));
    EXPECT_TRUE(hasKeyChangeTag(QStringLiteral("Keychange!")));
    EXPECT_TRUE(hasKeyChangeTag(QStringLiteral("keychange-2")));
    EXPECT_TRUE(hasKeyChangeTag(QStringLiteral("keychange") + QString::fromUtf8("\xC2\xB1") +
            QStringLiteral("1")));
    EXPECT_TRUE(hasKeyChangeTag(QStringLiteral(" KEYCHANGE ")));
    EXPECT_FALSE(hasKeyChangeTag(QStringLiteral("keychanges")));
    EXPECT_FALSE(hasKeyChangeTag(QStringLiteral("nokeychange")));
    EXPECT_FALSE(hasKeyChangeTag(QStringLiteral("keychange?")));
    EXPECT_FALSE(hasKeyChangeTag(QString()));
    EXPECT_TRUE(hasTempoChangeTag(lobster + QStringLiteral("tempochange")));
    EXPECT_TRUE(hasTempoChangeTag(QStringLiteral("a, tempochange+12")));
    EXPECT_FALSE(hasTempoChangeTag(QStringLiteral("tempochangeX")));
    EXPECT_FALSE(hasTempoChangeTag(lobster + QStringLiteral("keychange+1")));
}

TEST(BarGridTest, TintPrecedenceRedOrangeBlue) {
    Warnings w;
    EXPECT_EQ(Tint::None, bpmTint(w));
    EXPECT_EQ(Tint::None, keyTint(w));
    EXPECT_FALSE(tintColor(Tint::None).isValid());
    EXPECT_TRUE(bpmTooltip(w).isEmpty());
    EXPECT_TRUE(keyTooltip(w).isEmpty());
    w.gridApproved = true;
    EXPECT_EQ(Tint::Approved, bpmTint(w));
    w.irregular = true;
    EXPECT_EQ(Tint::Irregular, bpmTint(w));
    EXPECT_TRUE(bpmTooltip(w).contains(QStringLiteral("irregular")));
    w.tempoChangeSeconds = {65.0, 12.4};
    EXPECT_EQ(Tint::Warning, bpmTint(w)); // red beats orange
    EXPECT_EQ(Tint::None, keyTint(w));    // the key cell only shows key changes
    EXPECT_TRUE(bpmTooltip(w).contains(QStringLiteral("0:12, 1:05")));
    w.keyChangeTag = true;
    EXPECT_EQ(Tint::Warning, keyTint(w));
    EXPECT_TRUE(keyTooltip(w).contains(QStringLiteral("no key-change marker yet")));
    // all three colours differ and are see-through
    const QColor red = tintColor(Tint::Warning);
    const QColor orange = tintColor(Tint::Irregular);
    const QColor blue = tintColor(Tint::Approved);
    EXPECT_NE(red, orange);
    EXPECT_NE(orange, blue);
    EXPECT_LT(red.alpha(), 255);
    EXPECT_GT(blue.blue(), blue.red());
    EXPECT_GT(red.red(), red.blue());
}

TEST(BarGridTest, MarkerHotcuesGiveWarningPositions) {
    QList<CuePointer> cues{
            cue(1, 48000.0 * 30, kKeyChangeMarker + QStringLiteral(" up")),
            cue(2, 48000.0 * 90, kTempoChangeMarker),
            cue(3, 48000.0 * 100, kOneMarker),
            cue(4, 48000.0 * 110, kKeyChangeMarker, CueType::Loop), // loops don't count
            cue(5, 48000.0 * 120, QStringLiteral("plain"))};
    Warnings w;
    addMarkerWarnings(&w, cues, 48000.0);
    EXPECT_EQ(QList<double>{30.0}, w.keyChangeSeconds);
    EXPECT_EQ(QList<double>{90.0}, w.tempoChangeSeconds);
    EXPECT_TRUE(w.keyChange());
    EXPECT_TRUE(w.tempoChange());
    EXPECT_FALSE(w.keyChangeTag);
}

TEST(BarGridTest, ApprovalKeepsIrregularInTheSig) {
    const BeatsPointer pBeats = grid();
    Row row;
    row.ones = {beatPos(0), beatPos(6)}; // 6 beats apart: irregular
    TrackBars bars = computeBars(&row, {}, QString(), pBeats);
    ASSERT_TRUE(bars.irregular);
    const std::optional<Row> approved = rowApproved(&row, bars.resolved, bars.sig, bars.irregular);
    ASSERT_TRUE(approved);
    EXPECT_TRUE(sigIrregular(approved->gridSig));
    EXPECT_EQ(bars.sig, sigBase(approved->gridSig));
    bars = computeBars(&*approved, {}, QString(), pBeats);
    EXPECT_TRUE(bars.approved); // the suffix doesn't break the fingerprint match
    // an old CP165 approval (no suffix) still counts, as regular
    Row old = *approved;
    old.gridSig = sigBase(old.gridSig);
    EXPECT_FALSE(sigIrregular(old.gridSig));
    EXPECT_TRUE(computeBars(&old, {}, QString(), pBeats).approved);
}

TEST(BarGridTest, CP192MigratedMarkerLabel) {
    // Andy: downbeat = ↓, ONE (phrase start) = ❶ (was ❶ / Ⓟ).
    const QString oldDownbeat = QString::fromUtf8("\xE2\x9D\xB6"); // ❶
    const QString oldPhrase = QString::fromUtf8("\xE2\x93\x85");   // Ⓟ
    EXPECT_EQ(kOneMarker, QString::fromUtf8("\xE2\x86\x93"));
    EXPECT_EQ(kPhraseMarker, oldDownbeat);
    EXPECT_EQ(kOneMarker + QStringLiteral(" sync"), migratedMarkerLabel(oldDownbeat + " sync"));
    EXPECT_EQ(kPhraseMarker, migratedMarkerLabel(oldPhrase));
    EXPECT_EQ(MarkerKind::One, markerKindOf(migratedMarkerLabel(oldDownbeat)));
    EXPECT_EQ(MarkerKind::Phrase, markerKindOf(migratedMarkerLabel(oldPhrase)));
    // several types + the unchecked mark: only the old symbols change, order kept
    EXPECT_EQ(kUncheckedMark + " " + kTempoChangeMarker + kOneMarker + kChorusMarker + " 1>2",
            migratedMarkerLabel(kUncheckedMark + " " + kTempoChangeMarker + oldDownbeat +
                    kChorusMarker + " 1>2"));
    // a symbol inside the plain text is text, not a marker
    EXPECT_EQ(kDropMarker + QStringLiteral(" x") + oldDownbeat,
            migratedMarkerLabel(kDropMarker + QStringLiteral(" x") + oldDownbeat));
    EXPECT_EQ(QStringLiteral("plain"), migratedMarkerLabel(QStringLiteral("plain")));
    EXPECT_EQ(QString(), migratedMarkerLabel(QString()));
}

TEST_F(BarGridStoreTest, CP192MarkerSymbolsMigratedOncePerDatabase) {
    const TrackId id = addLibraryRow(13);
    const QString oldDownbeat = QString::fromUtf8("\xE2\x9D\xB6");
    const QString oldPhrase = QString::fromUtf8("\xE2\x93\x85");
    QSqlQuery query(dbConnection());
    ASSERT_TRUE(query.prepare(QStringLiteral(
            "INSERT INTO cues (track_id, type, position, length, hotcue, label, color) "
            "VALUES (:id, 1, :pos, 0, :hotcue, :label, 0)")));
    auto addCue = [&](int hotcue, const QString& label) {
        query.bindValue(QStringLiteral(":id"), id.toVariant());
        query.bindValue(QStringLiteral(":pos"), 1000.0 * hotcue);
        query.bindValue(QStringLiteral(":hotcue"), hotcue);
        query.bindValue(QStringLiteral(":label"), label);
        ASSERT_TRUE(query.exec()) << query.lastError().text().toStdString();
    };
    addCue(1, oldDownbeat);
    addCue(2, oldPhrase + QStringLiteral(" verse"));
    addCue(3, QStringLiteral("plain"));
    auto labels = [&]() {
        QStringList result;
        QSqlQuery read(dbConnection());
        EXPECT_TRUE(read.exec(QStringLiteral("SELECT label FROM cues ORDER BY hotcue")));
        while (read.next()) {
            result.append(read.value(0).toString());
        }
        return result;
    };
    EXPECT_EQ(2, migrateMarkerSymbols(dbConnection()));
    EXPECT_EQ(QStringList({kOneMarker, kPhraseMarker + QStringLiteral(" verse"),
                      QStringLiteral("plain")}),
            labels());
    // once: a ❶ set afterwards (= the new ONE) stays a ❶
    addCue(4, kPhraseMarker);
    EXPECT_EQ(0, migrateMarkerSymbols(dbConnection()));
    { Store store(dbConnection()); } // the Store runs it too - still nothing
    EXPECT_EQ(kPhraseMarker, labels().constLast());
}

TEST_F(BarGridStoreTest, LibraryWarningsFromCuesTableRowAndLiveDeck) {
    const TrackId id = addLibraryRow(11);
    const TrackId other = addLibraryRow(12);
    QSqlQuery query(dbConnection());
    ASSERT_TRUE(query.exec(QStringLiteral("UPDATE library SET samplerate = 48000")));
    ASSERT_TRUE(query.prepare(QStringLiteral(
            "INSERT INTO cues (track_id, type, position, length, hotcue, label, color) "
            "VALUES (:id, :type, :pos, 0, :hotcue, :label, 0)")));
    auto addCue = [&](TrackId track, int type, double seconds, int hotcue, const QString& label) {
        query.bindValue(QStringLiteral(":id"), track.toVariant());
        query.bindValue(QStringLiteral(":type"), type);
        query.bindValue(QStringLiteral(":pos"), seconds * 48000.0 * 2); // engine samples
        query.bindValue(QStringLiteral(":hotcue"), hotcue);
        query.bindValue(QStringLiteral(":label"), label);
        ASSERT_TRUE(query.exec()) << query.lastError().text().toStdString();
    };
    addCue(id, 1, 30.0, 1, kKeyChangeMarker + QStringLiteral(" drop"));
    addCue(id, 1, 60.0, 2, QStringLiteral("plain"));
    addCue(other, 1, 45.0, 1, kTempoChangeMarker);
    Row row;
    row.approved = true;
    row.gridSig = QStringLiteral("abc|irregular");
    ASSERT_TRUE(ensureTable(dbConnection()));
    ASSERT_TRUE(storeRow(dbConnection(), id, row, QDateTime::currentDateTime()));

    Store store(dbConnection());
    Warnings w = store.warnings(id, QStringLiteral("Keychange!"), 120.0);
    EXPECT_EQ(QList<double>{30.0}, w.keyChangeSeconds);
    EXPECT_TRUE(w.keyChangeTag);
    EXPECT_TRUE(w.gridApproved); // no BPM-approval store here: the row decides
    EXPECT_TRUE(w.irregular);
    EXPECT_EQ(Tint::Irregular, bpmTint(w));
    EXPECT_EQ(Tint::Warning, keyTint(w));
    w = store.warnings(other, QString(), 120.0);
    EXPECT_EQ(QList<double>{45.0}, w.tempoChangeSeconds);
    EXPECT_FALSE(w.gridApproved);
    EXPECT_EQ(Tint::Warning, bpmTint(w));

    // a loaded deck's look wins (marker deleted, grid moved → not approved any more)
    QSignalSpy spy(&store, &Store::warningsChanged);
    Warnings live;
    store.noteLive(id, live);
    store.noteLive(id, live); // same again: no second signal
    EXPECT_EQ(1, spy.count());
    w = store.warnings(id, QStringLiteral("Keychange!"), 120.0);
    EXPECT_TRUE(w.keyChangeSeconds.isEmpty());
    EXPECT_FALSE(w.gridApproved);
    EXPECT_TRUE(w.keyChangeTag); // tags always from the comment
}

// ---- step 6 (CP167): smart-playlist rules `bars:<rule>`.

TEST(BarGridTest, PlaylistRulesParseAndMatch) {
    PlaylistRule rule = PlaylistRule::ApprovedOnes;
    EXPECT_TRUE(parsePlaylistRule(QStringLiteral(" KeyTodo "), &rule));
    EXPECT_EQ(PlaylistRule::KeyChangeNoMarker, rule);
    EXPECT_TRUE(parsePlaylistRule(QStringLiteral("keymarker"), &rule));
    EXPECT_EQ(PlaylistRule::KeyChangeMarker, rule);
    EXPECT_TRUE(parsePlaylistRule(QStringLiteral("tempotodo"), &rule));
    EXPECT_EQ(PlaylistRule::TempoChangeNoMarker, rule);
    EXPECT_TRUE(parsePlaylistRule(QStringLiteral("tempomarker"), &rule));
    EXPECT_EQ(PlaylistRule::TempoChangeMarker, rule);
    EXPECT_TRUE(parsePlaylistRule(QStringLiteral("approved"), &rule));
    EXPECT_EQ(PlaylistRule::ApprovedOnes, rule);
    EXPECT_FALSE(parsePlaylistRule(QStringLiteral("bogus"), &rule));
    EXPECT_EQ(PlaylistRule::ApprovedOnes, rule); // untouched

    Warnings tagOnly;
    tagOnly.keyChangeTag = true;
    tagOnly.tempoChangeTag = true;
    EXPECT_TRUE(matchesPlaylistRule(PlaylistRule::KeyChangeNoMarker, tagOnly, true));
    EXPECT_FALSE(matchesPlaylistRule(PlaylistRule::KeyChangeMarker, tagOnly, true));
    EXPECT_TRUE(matchesPlaylistRule(PlaylistRule::TempoChangeNoMarker, tagOnly, true));
    EXPECT_FALSE(matchesPlaylistRule(PlaylistRule::TempoChangeMarker, tagOnly, true));

    Warnings marked = tagOnly;
    marked.keyChangeSeconds = {30.0};
    marked.tempoChangeSeconds = {60.0};
    EXPECT_FALSE(matchesPlaylistRule(PlaylistRule::KeyChangeNoMarker, marked, true));
    EXPECT_TRUE(matchesPlaylistRule(PlaylistRule::KeyChangeMarker, marked, true));
    EXPECT_FALSE(matchesPlaylistRule(PlaylistRule::TempoChangeNoMarker, marked, true));
    EXPECT_TRUE(matchesPlaylistRule(PlaylistRule::TempoChangeMarker, marked, true));
    // a marker without the tag still counts as "with marker"
    Warnings markerOnly;
    markerOnly.keyChangeSeconds = {10.0};
    EXPECT_TRUE(matchesPlaylistRule(PlaylistRule::KeyChangeMarker, markerOnly, true));

    Warnings approved;
    approved.gridApproved = true;
    EXPECT_TRUE(matchesPlaylistRule(PlaylistRule::ApprovedOnes, approved, true));
    EXPECT_FALSE(matchesPlaylistRule(PlaylistRule::ApprovedOnes, approved, false)); // Not 4/4
    EXPECT_FALSE(matchesPlaylistRule(PlaylistRule::ApprovedOnes, Warnings(), true));
}

TEST_F(BarGridStoreTest, SmartPlaylistRulesSelectTheRightTracks) {
    const TrackId keyTodo = addLibraryRow(21);
    const TrackId keyMarker = addLibraryRow(22);
    const TrackId tempoTodo = addLibraryRow(23);
    const TrackId tempoMarker = addLibraryRow(24);
    const TrackId approvedBars = addLibraryRow(25);
    const TrackId approvedWaltz = addLibraryRow(26);
    addLibraryRow(27); // nothing
    QSqlQuery query(dbConnection());
    ASSERT_TRUE(query.exec(QStringLiteral("UPDATE library SET samplerate = 48000")));
    ASSERT_TRUE(query.exec(QStringLiteral(
            "UPDATE library SET comment = 'Keychange!' WHERE id IN (21, 22)")));
    ASSERT_TRUE(query.exec(QString::fromUtf8(
            "UPDATE library SET comment = 'Zouk, \xF0\x9F\xA6\x9Etempochange' "
            "WHERE id = 23")));
    ASSERT_TRUE(query.prepare(QStringLiteral(
            "INSERT INTO cues (track_id, type, position, length, hotcue, label, color) "
            "VALUES (:id, 1, 96000, 0, 1, :label, 0)")));
    query.bindValue(QStringLiteral(":id"), keyMarker.toVariant());
    query.bindValue(QStringLiteral(":label"), kKeyChangeMarker);
    ASSERT_TRUE(query.exec()) << query.lastError().text().toStdString();
    query.bindValue(QStringLiteral(":id"), tempoMarker.toVariant());
    query.bindValue(QStringLiteral(":label"), QString(kTempoChangeMarker + QStringLiteral(" bridge")));
    ASSERT_TRUE(query.exec()) << query.lastError().text().toStdString();
    ASSERT_TRUE(ensureTable(dbConnection()));
    Row bars;
    bars.approved = true;
    bars.gridSig = QStringLiteral("abc");
    ASSERT_TRUE(storeRow(dbConnection(), approvedBars, bars, QDateTime::currentDateTime()));
    Row waltz = bars;
    waltz.mode = Mode::NoOnes;
    ASSERT_TRUE(storeRow(dbConnection(), approvedWaltz, waltz, QDateTime::currentDateTime()));

    // no store yet → the search node matches nothing (never everything)
    EXPECT_EQ(QStringLiteral("0"),
            BarRuleFilterNode(PlaylistRule::KeyChangeNoMarker).toSql());

    Store store(dbConnection());
    EXPECT_EQ(QList<TrackId>{keyTodo}, store.tracksMatching(PlaylistRule::KeyChangeNoMarker));
    EXPECT_EQ(QList<TrackId>{keyMarker}, store.tracksMatching(PlaylistRule::KeyChangeMarker));
    EXPECT_EQ(QList<TrackId>{tempoTodo},
            store.tracksMatching(PlaylistRule::TempoChangeNoMarker));
    EXPECT_EQ(QList<TrackId>{tempoMarker},
            store.tracksMatching(PlaylistRule::TempoChangeMarker));
    EXPECT_EQ(QList<TrackId>{approvedBars}, store.tracksMatching(PlaylistRule::ApprovedOnes));

    EXPECT_EQ(QStringLiteral("id IN (21)"),
            BarRuleFilterNode(PlaylistRule::KeyChangeNoMarker).toSql());
    EXPECT_EQ(QStringLiteral("id IN (25)"), BarRuleFilterNode(PlaylistRule::ApprovedOnes).toSql());

    // a deck sets the key-change marker on the to-do track → it moves lists at once
    Warnings live;
    live.keyChangeSeconds = {42.0};
    store.noteLive(keyTodo, live);
    EXPECT_TRUE(store.tracksMatching(PlaylistRule::KeyChangeNoMarker).isEmpty());
    EXPECT_EQ((QList<TrackId>{keyTodo, keyMarker}),
            store.tracksMatching(PlaylistRule::KeyChangeMarker));
}

TEST(BarGridTest, AutoMarkersAreTypedAndUnchecked) {
    const CuePointer pCue = cue(5, 48000.0 * 18,
            autoMarkerLabel(MarkerKind::TempoChange, QStringLiteral("123>102")));
    EXPECT_EQ(kUncheckedMark + QChar(' ') + kTempoChangeMarker + QStringLiteral(" 123>102"),
            pCue->getLabel());
    EXPECT_TRUE(isUnchecked(*pCue));
    EXPECT_EQ(MarkerKind::TempoChange, markerKindOf(pCue->getLabel()));
    EXPECT_EQ(QStringLiteral("123>102"), plainLabel(pCue->getLabel()));
    // faded like any unchecked cue
    EXPECT_EQ(fadedColor(RgbColor::toQColor(pCue->getColor())), displayColor(*pCue));
    // still "to do": an unchecked marker gives no warning position
    Warnings w;
    addMarkerWarnings(&w, {pCue}, 48000.0);
    EXPECT_TRUE(w.tempoChangeSeconds.isEmpty());
    // ✓ in the hotcue menu (= setUnchecked false) confirms it, type kept
    ASSERT_TRUE(setUnchecked(pCue.get(), false));
    EXPECT_EQ(kTempoChangeMarker + QStringLiteral(" 123>102"), pCue->getLabel());
    EXPECT_FALSE(setUnchecked(pCue.get(), true)); // typed = checked for good
    addMarkerWarnings(&w, {pCue}, 48000.0);
    EXPECT_EQ(QList<double>{18.0}, w.tempoChangeSeconds);
    // pressing T (or any type) on an unchecked auto marker confirms it too
    const CuePointer pKey = cue(6, 48000.0 * 60,
            autoMarkerLabel(MarkerKind::KeyChange, QStringLiteral("+2")));
    setMarker(pKey.get(), MarkerKind::KeyChange, kNoTypeColor);
    EXPECT_EQ(kKeyChangeMarker + QStringLiteral(" +2"), pKey->getLabel());
    EXPECT_FALSE(isUnchecked(*pKey));
}

TEST(BarGridTest, AutoMarkerPlanUsesPadNineUpAndNeverOverwrites) {
    // N3 (Andy): pads 9-16 first, the free pads 5-8 only when full.
    const QList<AutoMarkerSuggestion> suggestions =
            parseTempoPoints(QStringLiteral("18:123>102;112:107>78;148:79>121"));
    ASSERT_EQ(3, suggestions.size());
    EXPECT_EQ(QStringLiteral("107>78"), suggestions[1].detail);
    EXPECT_EQ(112.0, suggestions[1].seconds);
    // pads 1, 2, 9 and 11 taken (0-based 0, 1, 8, 10); a checked ⏱ already near 150 s
    const QList<ExistingHotcue> existing{
            {0, MarkerKind::None, 5},
            {1, MarkerKind::One, 10},
            {8, MarkerKind::None, 30},
            {10, MarkerKind::TempoChange, 150}};
    const auto snap = [](double s) { return std::round(s * 2) / 2; };
    AutoMarkerPlan plan = planAutoMarkers(suggestions, existing, {}, snap);
    ASSERT_EQ(2, plan.placements.size());
    EXPECT_EQ(9, plan.placements[0].slot); // pad 10: pad 9 is taken, pads 1–8 not used
    EXPECT_EQ(18.0, plan.placements[0].seconds);
    EXPECT_EQ(11, plan.placements[1].slot); // pad 12: pad 11 taken
    EXPECT_EQ(autoMarkerLabel(MarkerKind::TempoChange, QStringLiteral("107>78")),
            plan.placements[1].label);
    EXPECT_EQ(1, plan.alreadyMarked); // 148 s is within 15 s of the ⏱ at 150 s
    EXPECT_EQ(0, plan.fallback);
    // placed before (kept, confirmed or deleted) = never again
    plan = planAutoMarkers(suggestions,
            existing,
            {autoMarkerKey(suggestions[0]), QStringLiteral("tempo:112")},
            snap);
    EXPECT_TRUE(plan.placements.isEmpty());
    EXPECT_EQ(2, plan.alreadyPlaced);
    // full pads 9–16: the free pads 5–8 (pad 6 taken), counted as fallback
    QList<ExistingHotcue> full;
    for (int slot = kAutoMarkerFirstSlot; slot < kAutoMarkerSlotCount; ++slot) {
        full.append({slot, MarkerKind::None, 1});
    }
    full.append({5, MarkerKind::None, 2});
    plan = planAutoMarkers(suggestions, full, {}, nullptr);
    ASSERT_EQ(3, plan.placements.size());
    EXPECT_EQ(4, plan.placements[0].slot);
    EXPECT_EQ(6, plan.placements[1].slot);
    EXPECT_EQ(7, plan.placements[2].slot);
    EXPECT_EQ(3, plan.fallback);
    EXPECT_EQ(0, plan.noFreePad);
    // full pads 5–16: skipped and counted, nothing overwritten
    for (int slot = kAutoMarkerFallbackSlot; slot < kAutoMarkerFirstSlot; ++slot) {
        full.append({slot, MarkerKind::None, 1});
    }
    plan = planAutoMarkers(suggestions, full, {}, nullptr);
    EXPECT_TRUE(plan.placements.isEmpty());
    EXPECT_EQ(3, plan.noFreePad);
    // two suggestions close together: the second sees the first as "already marked"
    plan = planAutoMarkers(parseTempoPoints(QStringLiteral("40:120>100;50:100>90")), {}, {}, nullptr);
    EXPECT_EQ(1, plan.placements.size());
    EXPECT_EQ(kAutoMarkerFirstSlot, plan.placements[0].slot);
    EXPECT_EQ(1, plan.alreadyMarked);
}

// Andy: chorus markers found by the box arrive faded on pads 9 and up, pads 2-8
// stay free for loops.
TEST(BarGridTest, AutoChorusesGoToPadNineUpNeverToTheLoopPads) {
    EXPECT_EQ(MarkerKind::Chorus, autoMarkerKindOf(QStringLiteral("chorus")));
    EXPECT_EQ(MarkerKind::TempoChange, autoMarkerKindOf(QStringLiteral("tempo")));
    EXPECT_EQ(MarkerKind::KeyChange, autoMarkerKindOf(QStringLiteral("key")));
    EXPECT_EQ(MarkerKind::None, autoMarkerKindOf(QStringLiteral("bridge")));
    const QList<AutoMarkerSuggestion> suggestions{
            {MarkerKind::Chorus, 50.2, QString()},
            {MarkerKind::Chorus, 100.0, QString()},
            {MarkerKind::Chorus, 150.0, QString()}};
    EXPECT_EQ(QStringLiteral("chorus:50"), autoMarkerKey(suggestions[0]));
    const auto snap = [](double s) { return std::round(s); };
    // pad 9 taken; his own drop + chorus marker already at 101 s
    AutoMarkerPlan plan = planAutoMarkers(suggestions,
            {{0, MarkerKind::Start, 0},
                    {8, MarkerKind::TempoChange, 50},
                    {9, MarkerKind::Drop, 101, true}},
            {},
            snap);
    ASSERT_EQ(2, plan.placements.size());
    EXPECT_EQ(10, plan.placements[0].slot);
    EXPECT_EQ(50.0, plan.placements[0].seconds);
    EXPECT_EQ(kUncheckedMark + QChar(' ') + kChorusMarker, plan.placements[0].label);
    EXPECT_EQ(11, plan.placements[1].slot);
    EXPECT_EQ(1, plan.alreadyMarked);
    // 9-16 full: on past 16, pads 5-8 stay free
    QList<ExistingHotcue> full;
    for (int slot = kAutoMarkerFirstSlot; slot < kAutoMarkerSlotCount; ++slot) {
        full.append({slot, MarkerKind::None, 1});
    }
    plan = planAutoMarkers(suggestions, full, {}, snap);
    ASSERT_EQ(3, plan.placements.size());
    EXPECT_EQ(16, plan.placements[0].slot);
    EXPECT_EQ(18, plan.placements[2].slot);
    EXPECT_EQ(0, plan.fallback);
    // placed (and deleted) before, now calculated a little further on: not again.
    // A clearly different spot is a new suggestion.
    plan = planAutoMarkers(suggestions,
            {},
            {QStringLiteral("chorus:52"), QStringLiteral("chorus:92"), QStringLiteral("tempo:150")},
            snap);
    ASSERT_EQ(2, plan.placements.size());
    EXPECT_EQ(100.0, plan.placements[0].seconds);
    EXPECT_EQ(150.0, plan.placements[1].seconds);
    EXPECT_EQ(1, plan.alreadyPlaced);
}

TEST(BarGridTest, AutoMarkerMoveTargetsAndPlacedMarkers) {
    // N3 one-off move: first slot from pad 9 free on BOTH files of a pair.
    EXPECT_EQ(8, firstFreeSlot({{}, {}}));
    EXPECT_EQ(10, firstFreeSlot({{8}, {9}}));
    QSet<int> all;
    for (int slot = 8; slot < 16; ++slot) {
        all.insert(slot);
    }
    EXPECT_EQ(-1, firstFreeSlot({all}));
    // placed by Ctrl+B = same kind, within 3 s of a placed key (beat-snapped)
    const QSet<QString> placed{QStringLiteral("tempo:18"), QStringLiteral("key:155")};
    EXPECT_TRUE(isPlacedAutoMarker(MarkerKind::TempoChange, 18.4, placed));
    EXPECT_TRUE(isPlacedAutoMarker(MarkerKind::KeyChange, 153.0, placed));
    EXPECT_FALSE(isPlacedAutoMarker(MarkerKind::KeyChange, 18.0, placed));
    EXPECT_FALSE(isPlacedAutoMarker(MarkerKind::TempoChange, 25.0, placed));
    EXPECT_FALSE(isPlacedAutoMarker(MarkerKind::One, 18.0, placed));
}

namespace {

TEST(BarGridTest, OnePositionsSplitBarsAndPhrasesUpToTheEnd) {
    // andy-custom (2026-12-08): what the preview beat click gets.
    const BeatsPointer pBeats = grid();
    const BarCounter counter({4});
    const OnePositions ones = onePositions(*pBeats, counter, audio::FramePos(beatPos(21)));
    EXPECT_EQ((std::vector<double>{beatPos(4), beatPos(20)}), ones.phrases);
    // beat 0 is the bar before the ONE (counted backwards), not a phrase
    EXPECT_EQ((std::vector<double>{beatPos(0), beatPos(8), beatPos(12), beatPos(16)}), ones.bars);
    // no ONEs (Not 4/4) -> nothing to accent
    const OnePositions none = onePositions(*pBeats, BarCounter(), audio::FramePos(beatPos(21)));
    EXPECT_TRUE(none.bars.empty());
    EXPECT_TRUE(none.phrases.empty());
}

} // namespace

// Energy markers (Andy 2026-12-09): ↗ up / ↘ down, every type a phrase marker
// by default, ⊘ switches that off, ↓ can be added to a ⊘ marker.
TEST(BarGridTest, EnergyMarkersAndNoPhrase) {
    const CuePointer pCue = cue(3, beatPos(8), QString());
    ASSERT_TRUE(toggleMarker(pCue.get(), MarkerKind::VocalStart, kNoTypeColor));
    EXPECT_TRUE(marksPhrase(pCue->getLabel()));
    EXPECT_TRUE(marksOne(pCue->getLabel()));
    EXPECT_EQ(kVocalStartMarker, pCue->getLabel()); // no extra ❶ shown
    // ❶ on a voice marker is implied: the symbol goes, purple stays
    toggleMarker(pCue.get(), MarkerKind::Phrase, kNoTypeColor);
    EXPECT_EQ(QList<MarkerKind>({MarkerKind::VocalStart}), markerKindsOf(pCue->getLabel()));
    EXPECT_EQ(kVocalStartColor, pCue->getColor());
    // ↓ on a phrase marker is implied too
    toggleMarker(pCue.get(), MarkerKind::One, kNoTypeColor);
    EXPECT_EQ(QList<MarkerKind>({MarkerKind::VocalStart}), markerKindsOf(pCue->getLabel()));
    // ⊘: not a phrase, not a bar ONE
    ASSERT_TRUE(toggleMarker(pCue.get(), MarkerKind::NoPhrase, kNoTypeColor));
    EXPECT_EQ(kVocalStartMarker + kNoPhraseMarker, pCue->getLabel());
    EXPECT_FALSE(marksPhrase(pCue->getLabel()));
    EXPECT_FALSE(marksOne(pCue->getLabel()));
    EXPECT_EQ(kVocalStartColor, pCue->getColor());
    // + ↓ = voice + downbeat (a bar ONE, not a phrase)
    ASSERT_TRUE(toggleMarker(pCue.get(), MarkerKind::One, kNoTypeColor));
    EXPECT_EQ(QList<MarkerKind>({MarkerKind::VocalStart, MarkerKind::One, MarkerKind::NoPhrase}),
            markerKindsOf(pCue->getLabel()));
    EXPECT_FALSE(marksPhrase(pCue->getLabel()));
    EXPECT_TRUE(marksOne(pCue->getLabel()));
    EXPECT_EQ(kVocalStartColor, pCue->getColor());
    // ⊘ off again: a phrase marker, the ↓ is implied and goes
    ASSERT_TRUE(toggleMarker(pCue.get(), MarkerKind::NoPhrase, kNoTypeColor));
    EXPECT_EQ(QList<MarkerKind>({MarkerKind::VocalStart}), markerKindsOf(pCue->getLabel()));
    // ❶ (the phrase marker itself) can't be ⊘; nor can a plain cue / ↓
    const CuePointer pOne = cue(4, beatPos(8), kPhraseMarker);
    EXPECT_FALSE(toggleMarker(pOne.get(), MarkerKind::NoPhrase, kNoTypeColor));
    EXPECT_EQ(kPhraseMarker, pOne->getLabel());
    const CuePointer pPlain = cue(5, beatPos(8), QStringLiteral("x"));
    EXPECT_FALSE(toggleMarker(pPlain.get(), MarkerKind::NoPhrase, kNoTypeColor));
    // removing the last type also removes ⊘
    const CuePointer pDrop = cue(6, beatPos(8), kDropMarker + kNoPhraseMarker);
    toggleMarker(pDrop.get(), MarkerKind::Drop, kNoTypeColor);
    EXPECT_TRUE(markerKindsOf(pDrop->getLabel()).isEmpty());
    // ❶ on a ⊘ marker = "it IS a phrase marker": ⊘ goes, ❶ is then implied
    const CuePointer pUp = cue(7, beatPos(8), kEnergyUpMarker + kNoPhraseMarker);
    toggleMarker(pUp.get(), MarkerKind::Phrase, kNoTypeColor);
    EXPECT_EQ(QList<MarkerKind>({MarkerKind::EnergyUp}), markerKindsOf(pUp->getLabel()));
    // priority: chorus > up/down > voice > start > ONE
    EXPECT_EQ(MarkerKind::Chorus, markerKindOf(kEnergyUpMarker + kChorusMarker));
    EXPECT_EQ(MarkerKind::EnergyDown, markerKindOf(kVocalStartMarker + kEnergyDownMarker));
    EXPECT_EQ(MarkerKind::VocalStart, markerKindOf(kStartMarker + kVocalStartMarker));
    EXPECT_EQ(MarkerKind::Drop, markerKindOf(kEnergyUpMarker + kDropMarker));
    // type keys: the first key on a pad-typed cue can be ⊘ without losing the type
    const CuePointer pPad = cue(8, beatPos(8), kChorusMarker);
    EXPECT_EQ(TypeKeyResult::Typed,
            applyTypeKey(pPad.get(), Qt::Key_N, kNoTypeColor, /*replaceTypes*/ true));
    EXPECT_EQ(QList<MarkerKind>({MarkerKind::Chorus, MarkerKind::NoPhrase}),
            markerKindsOf(pPad->getLabel()));
    EXPECT_EQ(TypeKeyResult::Typed,
            applyTypeKey(pPad.get(), Qt::Key_Up, kNoTypeColor, /*replaceTypes*/ true));
    EXPECT_EQ(QList<MarkerKind>({MarkerKind::EnergyUp}), markerKindsOf(pPad->getLabel()));
    EXPECT_EQ(kEnergyUpColor, pPad->getColor());
}

// ANDY'S WISH (2026-12-21, note): "if I have a marker that is a chorus marker and
// I click on the one then it should become a phrase marker and not a chorus
// marker anymore" (Tagging pads 4-6 make new cues chorus markers automatically).
TEST(BarGridTest, OneOnAChorusMarkerMakesItAPhraseMarker) {
    // cue menu click / type key 1 on a chorus marker: phrase marker, chorus gone
    const CuePointer pChorus = cue(4, beatPos(8), markedLabel(MarkerKind::Chorus, "x"));
    ASSERT_TRUE(toggleMarker(pChorus.get(), MarkerKind::Phrase, kNoTypeColor));
    EXPECT_EQ(QList<MarkerKind>({MarkerKind::Phrase}), markerKindsOf(pChorus->getLabel()));
    EXPECT_EQ(QStringLiteral("x"), plainLabel(pChorus->getLabel()));
    EXPECT_EQ(kPhraseColor, pChorus->getColor());
    EXPECT_TRUE(marksPhrase(pChorus->getLabel()));
    const CuePointer pKeyed = cue(5, beatPos(16), markedLabel(MarkerKind::Chorus, QString()));
    EXPECT_EQ(TypeKeyResult::Typed, applyTypeKey(pKeyed.get(), Qt::Key_1, kNoTypeColor));
    EXPECT_EQ(QList<MarkerKind>({MarkerKind::Phrase}), markerKindsOf(pKeyed->getLabel()));
    // other types stay, only the chorus is swapped
    const CuePointer pMulti = cue(6, beatPos(24),
            markedLabel(QList<MarkerKind>{MarkerKind::Chorus, MarkerKind::KeyChange}, QString()));
    toggleMarker(pMulti.get(), MarkerKind::Phrase, kNoTypeColor);
    EXPECT_EQ(QList<MarkerKind>({MarkerKind::KeyChange, MarkerKind::Phrase}),
            markerKindsOf(pMulti->getLabel()));
    // an unchecked auto chorus he corrects to a phrase marker is checked
    const CuePointer pAuto = cue(9, beatPos(32), autoMarkerLabel(MarkerKind::Chorus, QString()));
    toggleMarker(pAuto.get(), MarkerKind::Phrase, kNoTypeColor);
    EXPECT_FALSE(isUnchecked(*pAuto));
    EXPECT_EQ(QList<MarkerKind>({MarkerKind::Phrase}), markerKindsOf(pAuto->getLabel()));
    // C still adds a chorus to a phrase marker (Phrase is then implied)
    toggleMarker(pAuto.get(), MarkerKind::Chorus, kNoTypeColor);
    EXPECT_EQ(QList<MarkerKind>({MarkerKind::Chorus}), markerKindsOf(pAuto->getLabel()));
}

// Energy markers one-off recolour: only colours the OLD rules gave.
TEST(BarGridTest, EnergyMarkerRecolour) {
    const RgbColor oldBlue(0x0044FF);
    const RgbColor oldPink(0xFCA6D7);
    EXPECT_EQ(kPhraseColor, recolouredMarker(kPhraseMarker, oldBlue));
    EXPECT_EQ(kStartColor, recolouredMarker(kStartMarker, oldBlue));
    EXPECT_EQ(kStartColor, recolouredMarker(kStartMarker, kStartChorusColor)); // pre-IDEA-39
    EXPECT_EQ(kDropColor, recolouredMarker(kDropMarker, oldPink));
    // ❶Ⓥ was blue (ONE won), now purple (voice wins)
    EXPECT_EQ(kVocalStartColor, recolouredMarker(kPhraseMarker + kVocalStartMarker, oldBlue));
    // red (off the count), his own colour, untyped, already right: untouched
    EXPECT_FALSE(recolouredMarker(kPhraseMarker, kMarkerColor).has_value());
    EXPECT_FALSE(recolouredMarker(kPhraseMarker, RgbColor(0x123456)).has_value());
    EXPECT_FALSE(recolouredMarker(QStringLiteral("sync"), oldBlue).has_value());
    EXPECT_FALSE(recolouredMarker(kChorusMarker, kStartChorusColor).has_value());
    EXPECT_FALSE(recolouredMarker(kOneMarker, kOneColor).has_value());
    EXPECT_FALSE(recolouredMarker(kVocalStartMarker, kVocalStartColor).has_value());
}
