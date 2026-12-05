#include <gtest/gtest.h>

#include <QSqlQuery>

#include "database/mixxxdb.h"
#include "library/bargrid/bargridstore.h"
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
    return CuePointer(new Cue(DbId(),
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
            Duration::fromSeconds(180));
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
    // all beats: ONEs marked, the rest plain beats
    plan.stride = 1;
    EXPECT_EQ(Line::One, plan.line(2));
    EXPECT_EQ(Line::Beat, plan.line(3));
    EXPECT_EQ(Line::One, plan.line(6));
    EXPECT_EQ(Line::One, plan.line(8));
    EXPECT_EQ(Line::One, plan.line(-2));
    // bars: only the ONEs (8 is a ONE although 4 + 4 from 2 would say 10)
    plan.stride = 4;
    EXPECT_EQ(Line::One, plan.line(8));
    EXPECT_EQ(Line::Skip, plan.line(10));
    EXPECT_EQ(Line::Skip, plan.line(7));
    // phrases: every 4th bar from its governing ONE (and backwards)
    plan.stride = 16;
    EXPECT_EQ(Line::One, plan.line(8));
    EXPECT_EQ(Line::Skip, plan.line(12));
    EXPECT_EQ(Line::One, plan.line(24));
    EXPECT_EQ(Line::One, plan.line(2));
    EXPECT_EQ(Line::Skip, plan.line(6));
    EXPECT_EQ(Line::One, plan.line(-14));
    EXPECT_EQ(Line::Skip, plan.line(-2));
    plan.stride = 0;
    EXPECT_EQ(Line::Skip, plan.line(8));
    // no bars: the old behaviour, counted from the first marker
    plan.pBars = nullptr;
    plan.stride = 4;
    EXPECT_EQ(Line::Beat, plan.line(8));
    EXPECT_EQ(Line::Beat, plan.line(-4));
    EXPECT_EQ(Line::Skip, plan.line(2));
    plan.stride = 1;
    EXPECT_EQ(Line::Beat, plan.line(3));
}
