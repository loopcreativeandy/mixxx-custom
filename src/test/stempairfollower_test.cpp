#include "library/stempairfollower.h"

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QSqlError>
#include <QSqlQuery>
#include <QTest>
#include <QThreadPool>
#include <functional>

#include "analyzer/analyzerthread.h"
#include "control/controlobject.h"
#include "library/bpmapproval/bpmapproval.h"
#include "library/startcue.h"
#include "mixer/loopundo.h"
#include "test/librarytest.h"
#include "track/bargrid.h"
#include "track/beats.h"
#include "track/keyfactory.h"
#include "track/track.h"

using namespace mixxx::stempair;

namespace {

TrackPointer trackWithBpm(double bpm) {
    TrackPointer pTrack = Track::newTemporary(QStringLiteral("/m/Artist - Title.mp3"));
    pTrack->setAudioProperties(mixxx::audio::ChannelCount(2),
            mixxx::audio::SampleRate(44100),
            mixxx::audio::Bitrate(320),
            mixxx::Duration::fromSeconds(180));
    if (bpm > 0) {
        pTrack->trySetBpm(mixxx::Bpm(bpm));
    }
    return pTrack;
}

PairSide side(int id, double bpm, bool approved = false, const QString& at = QString()) {
    PairSide s;
    s.id = TrackId(QVariant(id));
    s.label = QStringLiteral("Artist - Title");
    s.bpm = bpm;
    s.approved = approved;
    s.approvedAt = QDateTime::fromString(at, Qt::ISODate);
    return s;
}

} // namespace

// IDEA-36: only Andy's own edits travel to the other half.
TEST(StemPairFollowerTest, analysisAndTheFirstGridAreNotHisEdits) {
    TrackPointer pTrack = trackWithBpm(0);
    const Snapshot empty = snapshotOf(*pTrack);
    pTrack->trySetBpm(mixxx::Bpm(120));
    // The very first grid = analysis or a file tag.
    EXPECT_FALSE(isOwnGridEdit(empty, *pTrack, false));

    const Snapshot analysed = snapshotOf(*pTrack);
    pTrack->trySetBpm(mixxx::Bpm(121));
    // Changed by the analyzer thread (re-analysis) -> not his.
    EXPECT_FALSE(isOwnGridEdit(analysed, *pTrack, true));
    // Changed anywhere else -> his.
    EXPECT_TRUE(isOwnGridEdit(analysed, *pTrack, false));
    // Nothing changed -> nothing to do.
    EXPECT_FALSE(isOwnGridEdit(snapshotOf(*pTrack), *pTrack, false));
}

TEST(StemPairFollowerTest, keyEditsFollowTheSameRule) {
    TrackPointer pTrack = trackWithBpm(120);
    const Snapshot noKey = snapshotOf(*pTrack);
    pTrack->setKeys(KeyFactory::makeBasicKeys(
            mixxx::track::io::key::C_MAJOR, mixxx::track::io::key::ANALYZER));
    EXPECT_FALSE(isOwnKeyEdit(noKey, *pTrack, false)); // first key = analysis
    const Snapshot analysed = snapshotOf(*pTrack);
    pTrack->setKeys(KeyFactory::makeBasicKeys(
            mixxx::track::io::key::A_MINOR, mixxx::track::io::key::USER));
    EXPECT_FALSE(isOwnKeyEdit(analysed, *pTrack, true));
    EXPECT_TRUE(isOwnKeyEdit(analysed, *pTrack, false));
}

TEST(StemPairFollowerTest, offsetDirection) {
    // Stem audio 95 ms later: original -> stem moves forward, stem -> original back.
    EXPECT_DOUBLE_EQ(0.095, directedOffset(0.095, false));
    EXPECT_DOUBLE_EQ(-0.095, directedOffset(0.095, true));
}

TEST(StemPairFollowerTest, pairsThatAgreeAreLeftAlone) {
    EXPECT_TRUE(planSync({Pair{side(1, 120.0), side(2, 120.001)}}).isEmpty());
}

TEST(StemPairFollowerTest, theApprovedHalfWins) {
    auto steps = planSync({Pair{side(1, 169.97, true, "2026-12-07T10:00:00"), side(2, 84.98)}});
    ASSERT_EQ(1, steps.size());
    EXPECT_EQ(TrackId(QVariant(1)), steps[0].winner);
    EXPECT_TRUE(steps[0].winnerIsStem);
    EXPECT_TRUE(steps[0].grid);

    steps = planSync({Pair{side(1, 169.97), side(2, 84.98, true, "2026-12-01T10:00:00")}});
    ASSERT_EQ(1, steps.size());
    EXPECT_EQ(TrackId(QVariant(2)), steps[0].winner);
}

TEST(StemPairFollowerTest, bothApprovedTheNewerWinsNeitherTheOriginal) {
    auto steps = planSync({Pair{side(1, 97, true, "2026-12-06T10:00:00"),
            side(2, 96, true, "2026-12-07T09:00:00")}});
    ASSERT_EQ(1, steps.size());
    EXPECT_EQ(TrackId(QVariant(2)), steps[0].winner);

    steps = planSync({Pair{side(1, 97), side(2, 96)}});
    ASSERT_EQ(1, steps.size());
    EXPECT_EQ(TrackId(QVariant(2)), steps[0].winner);
    EXPECT_FALSE(steps[0].winnerIsStem);
}

TEST(StemPairFollowerTest, aHalfWithoutBpmNeverWinsTheGrid) {
    // Original not analysed yet: the stem's BPM goes over (Andy: unanalysed get it too).
    const auto steps = planSync({Pair{side(1, 128), side(2, 0)}});
    ASSERT_EQ(1, steps.size());
    EXPECT_TRUE(steps[0].winnerIsStem);
}

TEST(StemPairFollowerTest, keyOnlyDifference) {
    Pair pair{side(1, 120), side(2, 120)};
    pair.stem.key = mixxx::track::io::key::A_MINOR;
    pair.original.key = mixxx::track::io::key::C_MAJOR;
    const auto steps = planSync({pair});
    ASSERT_EQ(1, steps.size());
    EXPECT_FALSE(steps[0].grid);
    EXPECT_TRUE(steps[0].key);
    EXPECT_FALSE(steps[0].winnerIsStem);
}

class StemPairOffsetTest : public LibraryTest {};

TEST_F(StemPairOffsetTest, offsetCacheRoundTrip) {
    ASSERT_TRUE(ensureOffsetTable(dbConnection()));
    const TrackId stem(QVariant(7));
    const TrackId original(QVariant(3));
    EXPECT_FALSE(cachedOffset(dbConnection(), stem, original).has_value());
    ASSERT_TRUE(storeOffset(dbConnection(), stem, original, 0.097, 0.99));
    ASSERT_TRUE(storeOffset(dbConnection(), stem, original, 0.095, 0.98)); // replaces
    const auto offset = cachedOffset(dbConnection(), stem, original);
    ASSERT_TRUE(offset.has_value());
    EXPECT_DOUBLE_EQ(0.095, *offset);
}

// ---- B3 first link (Andy 2026-12-06 SPEC 2-3)

namespace {

mixxx::stemoriginal::HotcueSlot cueAt(double seconds,
        quint32 colour = 0xF8D200,
        const QString& label = QString()) {
    mixxx::stemoriginal::HotcueSlot slot;
    slot.used = true;
    slot.type = mixxx::CueType::HotCue;
    slot.startSeconds = seconds;
    slot.color = mixxx::RgbColor(colour);
    slot.label = label;
    return slot;
}

} // namespace

TEST(StemPairFollowerTest, firstLinkOriginalWinsAndEmptySlotsFillFromTheStem) {
    mixxx::stemoriginal::HotcueBank original;
    mixxx::stemoriginal::HotcueBank stem;
    original[0] = cueAt(10.0);
    stem[0] = cueAt(10.06); // same cue, codec delay apart -> nothing
    original[1] = cueAt(20.0);
    stem[1] = cueAt(25.0); // checked yellow on the stem, different -> conflict
    stem[2] = cueAt(30.0); // empty on the original -> fills it
    original[3] = cueAt(40.0); // empty on the stem -> gets it
    original[4] = cueAt(50.0);
    stem[4] = cueAt(55.0, 0xFF8000); // orange = unchecked habit -> replaced, no conflict

    const auto link = planHotcueLink(original, stem);
    ASSERT_TRUE(link.has_value());
    EXPECT_EQ((QList<int>{1, 3, 4}), link->toStem);
    EXPECT_EQ((QList<int>{2}), link->toOriginal);
    ASSERT_EQ(2, link->lost.size());
    EXPECT_EQ(1, link->lost[0].first);
    EXPECT_DOUBLE_EQ(25.0, link->lost[0].second.startSeconds);
    EXPECT_TRUE(link->conflict);
}

TEST(StemPairFollowerTest, firstLinkLeavesMatchingPairsAlone) {
    mixxx::stemoriginal::HotcueBank original;
    mixxx::stemoriginal::HotcueBank stem;
    EXPECT_FALSE(planHotcueLink(original, stem).has_value());
    original[5] = cueAt(12.0);
    stem[5] = cueAt(12.09);
    EXPECT_FALSE(planHotcueLink(original, stem).has_value());
    // Only orange / unchecked stem cues lost -> no conflict.
    stem[5] = cueAt(14.0, 0xF8D200, QString::fromUtf8("\xE2\x97\x8C"));
    const auto link = planHotcueLink(original, stem);
    ASSERT_TRUE(link.has_value());
    EXPECT_FALSE(link->conflict);
    EXPECT_TRUE(hotcueLinkReport({*link}).contains(QStringLiteral("hotcue 6 at 0:14.000")));
}

// ---- CP216: an analysis on one half never takes a cue away from the other one.

namespace {

/// The follower tells an analysis from his own edit by the thread it runs on.
class FakeAnalysis : public AnalyzerThread {
  public:
    FakeAnalysis(mixxx::DbConnectionPoolPtr pPool,
            UserSettingsPointer pConfig,
            std::function<void()> work)
            : AnalyzerThread(99, std::move(pPool), std::move(pConfig), AnalyzerModeFlags::All),
              m_work(std::move(work)) {
    }

  protected:
    void doRun() override {
        m_work();
    }

  private:
    const std::function<void()> m_work;
};

class StemPairCueFollowTest : public LibraryTest {
  protected:
    void SetUp() override {
        m_pFollower = std::make_unique<Follower>(dbConnection(), trackCollectionManager());
        m_original = addTrack(QStringLiteral("Artist - Title.mp3"));
        m_stem = addTrack(QStringLiteral("Artist - Title.stem.m4a"));
        ASSERT_TRUE(storeOffset(dbConnection(), m_stem, m_original, 0.0, 0.99));
        m_pOriginal = trackCollectionManager()->getTrackById(m_original);
        m_pStem = trackCollectionManager()->getTrackById(m_stem);
        ASSERT_TRUE(m_pOriginal && m_pStem);
    }

    TrackId addTrack(const QString& fileName) {
        const QString directory = QDir::tempPath() + QStringLiteral("/cp216");
        QSqlQuery query(dbConnection());
        query.prepare(QStringLiteral(
                "INSERT INTO track_locations (location, filename, directory, filesize, "
                "fs_deleted, needs_verification) VALUES (?, ?, ?, 1, 0, 0)"));
        query.addBindValue(QString(directory + QChar('/') + fileName));
        query.addBindValue(fileName);
        query.addBindValue(directory);
        EXPECT_TRUE(query.exec()) << query.lastError().text().toStdString();
        const QVariant location = query.lastInsertId();
        query.prepare(QStringLiteral(
                "INSERT INTO library (artist, title, location, duration, samplerate, channels, "
                "bitrate, mixxx_deleted, header_parsed) "
                "VALUES ('Artist', 'Title', ?, 180, 44100, 2, 320, 0, 1)"));
        query.addBindValue(location);
        EXPECT_TRUE(query.exec()) << query.lastError().text().toStdString();
        return TrackId(query.lastInsertId());
    }

    static CuePointer addCue(const TrackPointer& pTrack,
            int slot,
            double seconds,
            const QString& label = QString(),
            double endSeconds = -1) {
        const CuePointer pCue = pTrack->createAndAddCue(
                endSeconds < 0 ? mixxx::CueType::HotCue : mixxx::CueType::Loop,
                slot,
                mixxx::audio::FramePos(seconds * 44100),
                endSeconds < 0 ? mixxx::audio::kInvalidFramePos
                               : mixxx::audio::FramePos(endSeconds * 44100),
                mixxx::RgbColor(0xF8D200));
        pCue->setLabel(label);
        return pCue;
    }

    /// What the silence analyzer does at the end (first sound at `seconds`).
    void analyse(const TrackPointer& pTrack, double seconds) {
        FakeAnalysis thread(dbConnectionPooler(), config(), [&]() {
            pTrack->setMainCuePosition(mixxx::audio::FramePos(seconds * 44100));
            pTrack->createAndAddCue(mixxx::CueType::Intro,
                    Cue::kNoHotCue,
                    mixxx::audio::FramePos(seconds * 44100),
                    mixxx::audio::kInvalidFramePos);
            mixxx::startcue::applyToTrack(*pTrack);
        });
        thread.start();
        ASSERT_TRUE(thread.wait(30000));
    }

    /// Both tracks leave the decks, are saved and read back from the database.
    void saveAndReload() {
        trackCollectionManager()->saveTrack(m_pOriginal);
        trackCollectionManager()->saveTrack(m_pStem);
        m_pOriginal.reset();
        m_pStem.reset();
        QCoreApplication::processEvents();
        m_pOriginal = trackCollectionManager()->getTrackById(m_original);
        m_pStem = trackCollectionManager()->getTrackById(m_stem);
        ASSERT_TRUE(m_pOriginal && m_pStem);
    }

    static bool waitFor(const std::function<bool()>& done) {
        QElapsedTimer timer;
        timer.start();
        while (!done() && timer.elapsed() < 30000) {
            QCoreApplication::processEvents();
            QTest::qSleep(5);
        }
        return done();
    }

    static double at(const TrackPointer& pTrack, int slot) {
        const CuePointer pCue = pTrack->findHotcueByIndex(slot);
        return pCue ? pCue->getPosition().value() / 44100 : -1;
    }

    std::unique_ptr<Follower> m_pFollower;
    TrackId m_original;
    TrackId m_stem;
    TrackPointer m_pOriginal;
    TrackPointer m_pStem;
};

} // namespace

// ANDY'S WISH (2026-12-24 audit): "does an automatic step ever change or delete a cue
// he set himself?" - loading a new stem that was never analysed gave it the start
// marker on hotcue 1, and that replaced HIS hotcue 1 on the original.
TEST_F(StemPairCueFollowTest, StartMarkerOfANewStemKeepsHisHotcueOneOnTheOriginal) {
    addCue(m_pOriginal, 0, 42.0, QStringLiteral("mine"));
    m_pFollower->watchDeck(QStringLiteral("[Channel1]"), m_pStem);
    analyse(m_pStem, 0.1);
    ASSERT_NEAR(0.1, at(m_pStem, 0), 0.001);
    addCue(m_pStem, 5, 60.0); // his own edit: still follows
    ASSERT_TRUE(waitFor([&] { return at(m_pOriginal, 5) > 0; }));
    EXPECT_NEAR(42.0, at(m_pOriginal, 0), 0.001);
    EXPECT_EQ(QStringLiteral("mine"), m_pOriginal->findHotcueByIndex(0)->getLabel());
}

// Nothing to lose on the other half: the marker (and the pads it moved up) follow.
TEST_F(StemPairCueFollowTest, StartMarkerFollowsWhenNoCueGetsLost) {
    addCue(m_pOriginal, 0, 42.0, QStringLiteral("mine"));
    addCue(m_pStem, 0, 42.0, QStringLiteral("mine"));
    m_pFollower->watchDeck(QStringLiteral("[Channel1]"), m_pStem);
    analyse(m_pStem, 0.1);
    ASSERT_TRUE(waitFor([&] { return at(m_pOriginal, 1) > 0; }));
    EXPECT_NEAR(0.1, at(m_pOriginal, 0), 0.001);
    EXPECT_NEAR(42.0, at(m_pOriginal, 1), 0.001);
    EXPECT_EQ(QStringLiteral("mine"), m_pOriginal->findHotcueByIndex(1)->getLabel());
}

// His own edits: a saved loop set on another pad, the old pad cleared and reused.
TEST_F(StemPairCueFollowTest, ALoopSetOnAnotherPadFollows) {
    addCue(m_pOriginal, 3, 72.0, QString(), 80.0);
    const CuePointer pLoop = addCue(m_pStem, 3, 72.0, QString(), 80.0);
    m_pFollower->watchDeck(QStringLiteral("[Channel1]"), m_pStem);
    addCue(m_pStem, 5, 72.0, QString(), 80.0);
    m_pStem->removeCue(pLoop);
    addCue(m_pStem, 3, 72.0, mixxx::bargrid::kChorusMarker);
    ASSERT_TRUE(waitFor([&] {
        const CuePointer pCue = m_pOriginal->findHotcueByIndex(3);
        return pCue && pCue->getType() == mixxx::CueType::HotCue;
    }));
    const CuePointer pCopy = m_pOriginal->findHotcueByIndex(5);
    ASSERT_TRUE(pCopy);
    EXPECT_EQ(mixxx::CueType::Loop, pCopy->getType());
}

// ---- CP217: both halves on decks, an edit on one right after a copy from the other.

// ANDY'S WISH (2026-12-24 audit): stem and original are ONE song. A cue he set on one
// half within 2 s after the other half's edit arrived there never reached the other half.
TEST_F(StemPairCueFollowTest, CueSetRightAfterACopyArrivedFollowsToo) {
    ASSERT_TRUE(storeOffset(dbConnection(), m_stem, m_original, 0.04, 0.99));
    m_pFollower->watchDeck(QStringLiteral("[Channel1]"), m_pOriginal);
    m_pFollower->watchDeck(QStringLiteral("[Channel2]"), m_pStem);
    addCue(m_pOriginal, 2, 30.0);
    ASSERT_TRUE(waitFor([&] { return at(m_pStem, 2) > 0; }));
    addCue(m_pStem, 5, 60.04, QString(), 64.04); // at once, on the other deck
    ASSERT_TRUE(waitFor([&] { return at(m_pOriginal, 5) > 0; }));
    EXPECT_NEAR(60.0, at(m_pOriginal, 5), 0.001);
    EXPECT_EQ(mixxx::CueType::Loop, m_pOriginal->findHotcueByIndex(5)->getType());
    // The copy itself is no edit: it doesn't travel back and move anything.
    EXPECT_DOUBLE_EQ(30.0 * 44100, m_pOriginal->findHotcueByIndex(2)->getPosition().value());
    EXPECT_NEAR(30.04, at(m_pStem, 2), 0.001);
}

// The same for his BPM / beat grid.
TEST_F(StemPairCueFollowTest, BpmSetRightAfterACopyArrivedFollowsToo) {
    m_pOriginal->trySetBpm(mixxx::Bpm(120));
    m_pStem->trySetBpm(mixxx::Bpm(120));
    m_pFollower->watchDeck(QStringLiteral("[Channel1]"), m_pOriginal);
    m_pFollower->watchDeck(QStringLiteral("[Channel2]"), m_pStem);
    m_pOriginal->trySetBpm(mixxx::Bpm(100));
    ASSERT_TRUE(waitFor([&] { return m_pStem->getBpm() == 100; }));
    m_pStem->trySetBpm(mixxx::Bpm(101));
    ASSERT_TRUE(waitFor([&] { return m_pOriginal->getBpm() == 101; }));
    EXPECT_DOUBLE_EQ(101, m_pStem->getBpm());
}

// ANDY'S WISH (2026-12-24 audit): pads he moved by dragging one hotcue button onto
// another stay where he put them - also after the track was saved and loaded again,
// and on the other half of the pair.
TEST_F(StemPairCueFollowTest, DraggedPadsAreSavedOnBothHalves) {
    addCue(m_pStem, 0, 10.0);
    addCue(m_pStem, 1, 20.0, QString(), 24.0);
    addCue(m_pOriginal, 0, 10.0);
    addCue(m_pOriginal, 1, 20.0, QString(), 24.0);
    saveAndReload();
    ASSERT_NEAR(10.0, at(m_pStem, 0), 0.001);
    m_pFollower->watchDeck(QStringLiteral("[Channel1]"), m_pStem);
    m_pStem->swapHotcues(0, 1);
    EXPECT_TRUE(m_pStem->isDirty());
    ASSERT_TRUE(waitFor([&] { return at(m_pOriginal, 1) == 10.0; }));
    m_pFollower->watchDeck(QStringLiteral("[Channel1]"), nullptr);
    saveAndReload();
    for (const auto& pTrack : {m_pStem, m_pOriginal}) {
        EXPECT_NEAR(20.0, at(pTrack, 0), 0.001);
        EXPECT_NEAR(10.0, at(pTrack, 1), 0.001);
        EXPECT_EQ(mixxx::CueType::Loop, pTrack->findHotcueByIndex(0)->getType());
    }
}

// His real case of 2026-12-09: a loop on the stem goes to another pad, a marker takes
// the old one. The original (other sample rate) has both after it was saved.
TEST_F(StemPairCueFollowTest, LoopFromTheStemIsSavedOnTheOriginal) {
    ASSERT_TRUE(storeOffset(dbConnection(), m_stem, m_original, 0.0378231203791950, 0.99));
    m_pOriginal->setAudioProperties(mixxx::audio::ChannelCount(2),
            mixxx::audio::SampleRate(48000),
            mixxx::audio::Bitrate(320),
            mixxx::Duration::fromSeconds(180));
    const CuePointer pLoop = addCue(m_pStem, 3, 72.47, QString(), 93.12);
    m_pFollower->watchDeck(QStringLiteral("[Channel1]"), m_pStem);
    addCue(m_pStem, 5, 72.47, QString(), 93.12);
    m_pStem->removeCue(pLoop);
    addCue(m_pStem, 3, 72.47, mixxx::bargrid::kChorusMarker);
    m_pOriginal.reset(); // not on a deck: loaded, changed and saved by the follower
    const auto saved = [&](int slot) {
        QSqlQuery query(dbConnection());
        query.prepare(QStringLiteral(
                "SELECT type FROM cues WHERE track_id = ? AND hotcue = ?"));
        query.addBindValue(m_original.toVariant());
        query.addBindValue(slot);
        return query.exec() && query.next() ? query.value(0).toInt() : -1;
    };
    ASSERT_TRUE(waitFor([&] { return saved(3) != -1; }));
    EXPECT_EQ(static_cast<int>(mixxx::CueType::HotCue), saved(3));
    EXPECT_EQ(static_cast<int>(mixxx::CueType::Loop), saved(5));
}

// ---- CP225: BPM approvals and beats, pairs with shifted beats, Ctrl+Z with both halves.

namespace {

class StemPairBeatsTest : public StemPairCueFollowTest {
  protected:
    void SetUp() override {
        StemPairCueFollowTest::SetUp();
        m_pStore = std::make_unique<mixxx::bpmapproval::Store>(dbConnection());
    }

    static void setBeats(const TrackPointer& pTrack, double bpm, double firstBeatSeconds) {
        ASSERT_TRUE(pTrack->trySetBeats(mixxx::Beats::fromConstTempo(
                mixxx::audio::SampleRate(44100),
                mixxx::audio::FramePos(std::round(firstBeatSeconds * 44100)),
                mixxx::Bpm(bpm))));
    }

    /// Where the beat closest to `seconds` is.
    static double beatNear(const TrackPointer& pTrack, double seconds) {
        return pTrack->getBeats()
                       ->findClosestBeat(mixxx::audio::FramePos(seconds * 44100))
                       .value() /
                44100;
    }

    bool approved(const TrackPointer& pTrack) const {
        return m_pStore->isApproved(pTrack->getId(), pTrack->getBpm());
    }

    QList<ShiftedPair> shiftedPairs(std::optional<double> measured = std::nullopt) {
        saveAndReload();
        return findShiftedPairs(dbConnection(),
                loadPairs(dbConnection()),
                [this, measured](const Pair&) {
                    ++m_measured;
                    return measured;
                });
    }

    void forgetOffset() {
        QSqlQuery query(dbConnection());
        ASSERT_TRUE(query.exec(QStringLiteral("DELETE FROM andy_stem_offset")));
    }

    std::unique_ptr<mixxx::bpmapproval::Store> m_pStore;
    int m_measured = 0;
};

} // namespace

// ANDY'S WISH (2026-12-24, "I do want all of them built"): approving the BPM on one half
// must not move the beats of the other half when that one already has this BPM.
TEST_F(StemPairBeatsTest, BpmApprovalLeavesTheBeatsOfTheOtherHalf) {
    setBeats(m_pOriginal, 100, 0.10);
    setBeats(m_pStem, 100, 0.30);
    m_pFollower->followApproval({m_pStem}, false);
    EXPECT_NEAR(60.10, beatNear(m_pOriginal, 60.1), 0.001);
    EXPECT_TRUE(approved(m_pOriginal)); // the approval itself still goes over
    EXPECT_TRUE(approved(m_pStem));
}

// His case of 2026-12-09: the stem was at double the BPM, he halved it, and the approved
// beats of the original moved with it.
TEST_F(StemPairBeatsTest, CorrectedBpmLeavesTheBeatsOfTheOtherHalf) {
    setBeats(m_pOriginal, 75, 0.10);
    setBeats(m_pStem, 150, 0.30);
    m_pFollower->watchDeck(QStringLiteral("[Channel1]"), m_pStem);
    m_pStem->trySetBpm(mixxx::Bpm(75));
    ASSERT_TRUE(waitFor([&] { return approved(m_pOriginal); }));
    EXPECT_NEAR(60.10, beatNear(m_pOriginal, 60.1), 0.001);
}

// What still goes over: beats he moved, also in one go with a BPM correction, ...
TEST_F(StemPairBeatsTest, MovedBeatsStillGoOver) {
    setBeats(m_pOriginal, 75, 0.10);
    setBeats(m_pStem, 150, 0.10);
    m_pFollower->watchDeck(QStringLiteral("[Channel1]"), m_pStem);
    m_pStem->trySetBpm(mixxx::Bpm(75));
    QCoreApplication::processEvents();
    setBeats(m_pStem, 75, 0.30);
    ASSERT_TRUE(waitFor([&] { return approved(m_pOriginal); }));
    EXPECT_NEAR(60.30, beatNear(m_pOriginal, 60.3), 0.001);
}

// ... an approved grid, and a BPM the other half doesn't have yet.
TEST_F(StemPairBeatsTest, GridApprovalAndANewBpmStillGoOver) {
    setBeats(m_pOriginal, 100, 0.10);
    setBeats(m_pStem, 100, 0.30);
    m_pFollower->followApproval({m_pStem}, true);
    EXPECT_NEAR(60.30, beatNear(m_pOriginal, 60.3), 0.001);
    setBeats(m_pStem, 50, 0.30);
    m_pFollower->followApproval({m_pStem}, false);
    EXPECT_DOUBLE_EQ(50, m_pOriginal->getBpm());
}

// ANDY'S WISH (2026-12-24): "Sync Stems With Their Originals" also shows the pairs with
// the same BPM whose beats don't sit at the same place.
TEST_F(StemPairBeatsTest, ShiftedBeatsAreFound) {
    ASSERT_TRUE(storeOffset(dbConnection(), m_stem, m_original, 0.09, 0.99));
    setBeats(m_pOriginal, 100, 0.10);
    setBeats(m_pStem, 100, 0.09); // should be at 0.19
    const auto shifted = shiftedPairs();
    ASSERT_EQ(1, shifted.size());
    EXPECT_NEAR(-0.1, shifted[0].seconds, 0.001);
    EXPECT_EQ(0, m_measured); // offset known: no decoding
    EXPECT_EQ(QStringLiteral("Artist - Title: 100.00 BPM on both, the stem's beats are "
                             "100 ms early"),
            shiftLine(shifted[0]));
}

TEST_F(StemPairBeatsTest, BeatsApartByTheAudioDelayAreFine) {
    ASSERT_TRUE(storeOffset(dbConnection(), m_stem, m_original, 0.09, 0.99));
    setBeats(m_pOriginal, 100, 0.10);
    // A beat of 0.6 s: the stem's grid may start any number of beats later.
    setBeats(m_pStem, 100, 0.10 + 0.09 + 1.2);
    EXPECT_TRUE(shiftedPairs().isEmpty());
    // Never measured, but 0.09 s is a normal audio delay: nothing to decode either.
    forgetOffset();
    EXPECT_TRUE(shiftedPairs().isEmpty());
    EXPECT_EQ(0, m_measured);
}

TEST_F(StemPairBeatsTest, OnlySuspiciousPairsAreMeasured) {
    forgetOffset();
    setBeats(m_pOriginal, 100, 0.40);
    setBeats(m_pStem, 100, 0.20);
    auto shifted = shiftedPairs(0.04);
    EXPECT_EQ(1, m_measured);
    ASSERT_EQ(1, shifted.size());
    EXPECT_NEAR(-0.24, shifted[0].seconds, 0.001);
    EXPECT_FALSE(shifted[0].atLeast);
    // File missing: still listed, with what is certain.
    shifted = shiftedPairs(std::nullopt);
    ASSERT_EQ(1, shifted.size());
    EXPECT_NEAR(-0.20, shifted[0].seconds, 0.001);
    EXPECT_TRUE(shifted[0].atLeast);
    EXPECT_EQ(QStringLiteral("Artist - Title: 100.00 BPM on both, beats at least 200 ms apart"),
            shiftLine(shifted[0]));
    // The audio really is that far apart: the beats are right.
    EXPECT_TRUE(shiftedPairs(-0.20).isEmpty());
}

TEST(StemPairFollowerTest, OnlyAnApprovedGridDecidesShiftedBeats) {
    const ShiftedPair shifted{Pair{side(1, 92, true), side(2, 92)}, 0.2};
    EXPECT_FALSE(planShift(shifted, false, false)); // only he can tell
    EXPECT_FALSE(planShift(shifted, true, true));
    const auto step = planShift(shifted, false, true);
    ASSERT_TRUE(step);
    EXPECT_EQ(TrackId(QVariant(2)), step->winner);
    EXPECT_FALSE(step->winnerIsStem);
    EXPECT_TRUE(step->grid);
    EXPECT_TRUE(step->gridApproved);
}

namespace {

/// Original on deck 1, stem on deck 2, Ctrl+Z watching both.
class StemPairUndoTest : public StemPairCueFollowTest {
  protected:
    void SetUp() override {
        StemPairCueFollowTest::SetUp();
        m_controls.push_back(std::make_unique<ControlObject>(
                ConfigKey(QStringLiteral("[App]"), QStringLiteral("num_decks"))));
        m_controls.back()->set(2);
        for (const auto& group : {QStringLiteral("[Channel1]"), QStringLiteral("[Channel2]")}) {
            for (const auto& item : {QStringLiteral("loop_start_position"),
                         QStringLiteral("loop_end_position")}) {
                m_controls.push_back(std::make_unique<ControlObject>(ConfigKey(group, item)));
                m_controls.back()->set(-1);
            }
        }
        m_pUndo = std::make_unique<LoopUndo>(nullptr, 60 * 60 * 1000);
        m_pUndo->followPartner(m_pFollower.get());
        m_pUndo->setTrack(0, m_pOriginal);
        m_pUndo->setTrack(1, m_pStem);
        m_pFollower->watchDeck(QStringLiteral("[Channel1]"), m_pOriginal);
        m_pFollower->watchDeck(QStringLiteral("[Channel2]"), m_pStem);
        m_pUndo->flushPending();
        ASSERT_EQ(2, m_pUndo->deckCount());
    }

    void TearDown() override {
        m_pUndo.reset();
        m_controls.clear();
        StemPairCueFollowTest::TearDown();
    }

    int steps() {
        QCoreApplication::processEvents();
        m_pUndo->flushPending();
        return m_pUndo->stepCount();
    }

    std::vector<std::unique_ptr<ControlObject>> m_controls;
    std::unique_ptr<LoopUndo> m_pUndo;
};

} // namespace

// ANDY'S WISH (2026-12-24): stem and original on two decks, Ctrl+Z undoes his edits one
// after the other. The copy that arrives on the other half is not an edit of his.
TEST_F(StemPairUndoTest, TheCopyOnTheOtherHalfIsNoStep) {
    addCue(m_pOriginal, 1, 20.0);
    ASSERT_TRUE(waitFor([&] { return at(m_pStem, 1) > 0; }));
    EXPECT_EQ(1, steps());
    addCue(m_pOriginal, 2, 30.0);
    ASSERT_TRUE(waitFor([&] { return at(m_pStem, 2) > 0; }));
    EXPECT_EQ(2, steps());
    m_pUndo->slotUndo();
    EXPECT_LT(at(m_pOriginal, 2), 0);
    ASSERT_TRUE(waitFor([&] { return at(m_pStem, 2) < 0; })); // the copy goes along
    EXPECT_EQ(1, steps());
    m_pUndo->slotUndo(); // the edit before, not the copy again
    EXPECT_LT(at(m_pOriginal, 1), 0);
    ASSERT_TRUE(waitFor([&] { return at(m_pStem, 1) < 0; }));
    EXPECT_EQ(0, steps());
}

// Undoing an older edit on one half leaves what came from the other half since then.
TEST_F(StemPairUndoTest, UndoKeepsWhatCameFromTheOtherHalf) {
    addCue(m_pOriginal, 0, 10.0);
    ASSERT_TRUE(waitFor([&] { return at(m_pStem, 0) > 0; }));
    addCue(m_pStem, 5, 60.0); // his edit on the stem
    ASSERT_TRUE(waitFor([&] { return at(m_pOriginal, 5) > 0; }));
    steps();
    addCue(m_pOriginal, 2, 30.0); // new, moved and deleted on the original
    m_pOriginal->findHotcueByIndex(0)->setStartPosition(mixxx::audio::FramePos(11.0 * 44100));
    ASSERT_TRUE(waitFor([&] { return at(m_pStem, 2) > 0 && at(m_pStem, 0) > 10.5; }));
    steps();
    m_pUndo->setTrack(0, nullptr); // the original leaves its deck, its steps are gone
    EXPECT_EQ(1, steps());
    m_pUndo->slotUndo();
    EXPECT_LT(at(m_pStem, 5), 0);
    EXPECT_NEAR(30.0, at(m_pStem, 2), 0.001);
    EXPECT_NEAR(11.0, at(m_pStem, 0), 0.001);
}

// A cue he moved on the stem, then again on the original: undo on the stem still
// knows where it was first.
TEST_F(StemPairUndoTest, HisOwnOlderEditOfTheSameCueComesBack) {
    addCue(m_pOriginal, 0, 10.0);
    ASSERT_TRUE(waitFor([&] { return at(m_pStem, 0) > 0; }));
    steps();
    m_pStem->findHotcueByIndex(0)->setStartPosition(mixxx::audio::FramePos(20.0 * 44100));
    ASSERT_TRUE(waitFor([&] { return at(m_pOriginal, 0) > 15; }));
    steps();
    m_pOriginal->findHotcueByIndex(0)->setStartPosition(mixxx::audio::FramePos(30.0 * 44100));
    ASSERT_TRUE(waitFor([&] { return at(m_pStem, 0) > 25; }));
    EXPECT_EQ(3, steps());
    m_pUndo->slotUndo();
    ASSERT_TRUE(waitFor([&] { return at(m_pStem, 0) < 25; }));
    EXPECT_NEAR(20.0, at(m_pOriginal, 0), 0.001);
    steps();
    m_pUndo->slotUndo();
    EXPECT_NEAR(10.0, at(m_pStem, 0), 0.001);
    ASSERT_TRUE(waitFor([&] { return at(m_pOriginal, 0) < 15; }));
}

namespace {

class StemOnDriveTest : public StemPairBeatsTest {
  protected:
    void SetUp() override {
        StemPairBeatsTest::SetUp();
        m_pStem->setKeys(KeyFactory::makeBasicKeys(
                mixxx::track::io::key::C_MAJOR, mixxx::track::io::key::USER));
        m_pOriginal->setKeys(KeyFactory::makeBasicKeys(
                mixxx::track::io::key::C_MAJOR, mixxx::track::io::key::USER));
        setBeats(m_pOriginal, 100, 0.10);
        setBeats(m_pStem, 100, 0.10);
        connectNotice();
    }

    void connectNotice() {
        QObject::connect(m_pFollower.get(),
                &Follower::notice,
                m_pFollower.get(),
                [this](const QString& text) { m_notices.append(text); });
    }

    /// What the drive step does with a stem that has no file on the laptop.
    void setDriveThere(bool isThere) {
        QSqlQuery query(dbConnection());
        ASSERT_TRUE(query.exec(QStringLiteral("INSERT OR REPLACE INTO andy_drive_stem "
                                              "(location_id, local_location, state) "
                                              "SELECT location, 'x', %1 FROM library "
                                              "WHERE id = %2")
                                       .arg(isThere ? 0 : 1)
                                       .arg(m_stem.toString())));
        ASSERT_TRUE(query.exec(QStringLiteral("UPDATE track_locations SET fs_deleted = %1 "
                                              "WHERE id = (SELECT location FROM library "
                                              "WHERE id = %2)")
                                       .arg(isThere ? 0 : 1)
                                       .arg(m_stem.toString())));
    }

    bool nothingLeft() const {
        return loadCatchUp(dbConnection(), m_original).isEmpty();
    }

    QStringList m_notices;
};

} // namespace

// ANDY'S WISH (plan of 2026-12-09, built 2026-12-27): stems on the drive follow their
// originals. What he changes on the original while the drive is away reaches the stem
// when it is plugged in again, also after a restart of Mixxx.
TEST_F(StemOnDriveTest, ChangesMadeWhileTheDriveWasAwayArriveWhenItIsBack) {
    setDriveThere(false);
    m_pFollower->watchDeck(QStringLiteral("[Channel1]"), m_pOriginal);
    m_pOriginal->trySetBpm(mixxx::Bpm(97));
    QCoreApplication::processEvents();
    setBeats(m_pOriginal, 97, 0.30);
    m_pOriginal->setKeys(KeyFactory::makeBasicKeys(
            mixxx::track::io::key::A_MINOR, mixxx::track::io::key::USER));
    addCue(m_pOriginal, 2, 20, QStringLiteral("drop"));
    ASSERT_TRUE(waitFor([&] {
        const CatchUp noted = loadCatchUp(dbConnection(), m_original);
        return noted.grid && noted.key && noted.hotcues.contains(2);
    }));
    EXPECT_DOUBLE_EQ(100, m_pStem->getBpm());

    // Mixxx is restarted, first without the drive
    m_pFollower = std::make_unique<Follower>(dbConnection(), trackCollectionManager());
    connectNotice();
    m_pFollower->catchUp();
    EXPECT_FALSE(nothingLeft());
    EXPECT_DOUBLE_EQ(100, m_pStem->getBpm());

    m_notices.clear();
    setDriveThere(true);
    m_pFollower->catchUp();
    ASSERT_TRUE(waitFor([&] { return !m_notices.isEmpty(); }));
    EXPECT_TRUE(nothingLeft());
    EXPECT_NEAR(97, m_pStem->getBpm(), 0.001);
    EXPECT_NEAR(beatNear(m_pOriginal, 60), beatNear(m_pStem, 60), 0.001);
    EXPECT_EQ(mixxx::track::io::key::A_MINOR, m_pStem->getKeys().getGlobalKey());
    EXPECT_NEAR(20, at(m_pStem, 2), 0.001);
    EXPECT_TRUE(approved(m_pStem));
    EXPECT_EQ(1, m_notices.size()) << m_notices.join('|').toStdString(); // one for all
    saveAndReload();
    EXPECT_NEAR(97, m_pStem->getBpm(), 0.001);
    EXPECT_NEAR(20, at(m_pStem, 2), 0.001);
}

// A cue he deleted on the original goes away on the stem too.
TEST_F(StemOnDriveTest, ACueDeletedMeanwhileIsDeletedOnTheStem) {
    addCue(m_pOriginal, 1, 10);
    addCue(m_pStem, 1, 10);
    setDriveThere(false);
    m_pFollower->watchDeck(QStringLiteral("[Channel1]"), m_pOriginal);
    m_pOriginal->removeCue(m_pOriginal->findHotcueByIndex(1));
    ASSERT_TRUE(waitFor([&] { return !nothingLeft(); }));
    setDriveThere(true);
    m_pFollower->catchUp();
    ASSERT_TRUE(waitFor([&] { return nothingLeft(); }));
    EXPECT_FALSE(m_pStem->findHotcueByIndex(1));
}

// His latest edit wins: what he sets on the stem isn't covered by the older one.
TEST_F(StemOnDriveTest, ANewerEditOnTheStemIsNotOverwritten) {
    setDriveThere(false);
    addCue(m_pOriginal, 1, 10);
    addCue(m_pOriginal, 2, 20);
    m_pFollower->shareHotcues(m_pOriginal, {1, 2}, false);
    setBeats(m_pOriginal, 97, 0.10);
    m_pFollower->followApproval({m_pOriginal}, false);
    setDriveThere(true);
    addCue(m_pStem, 1, 15);
    m_pFollower->shareHotcues(m_pStem, {1}, false);
    setBeats(m_pStem, 98, 0.10);
    m_pFollower->followApproval({m_pStem}, false);
    m_pFollower->catchUp();
    ASSERT_TRUE(waitFor([&] { return nothingLeft(); }));
    EXPECT_NEAR(15, at(m_pStem, 1), 0.001);
    EXPECT_NEAR(15, at(m_pOriginal, 1), 0.001);
    EXPECT_NEAR(20, at(m_pStem, 2), 0.001);
    EXPECT_NEAR(98, m_pStem->getBpm(), 0.001);
    EXPECT_NEAR(98, m_pOriginal->getBpm(), 0.001);
}

// Pulled out before the audio could be compared: next time then.
TEST_F(StemOnDriveTest, UnpluggedWhileCatchingUpIsTriedAgain) {
    setDriveThere(false);
    addCue(m_pOriginal, 1, 10);
    m_pFollower->shareHotcues(m_pOriginal, {1}, false);
    forgetOffset();
    setDriveThere(true); // the file isn't there, though
    m_pFollower->catchUp();
    QThreadPool::globalInstance()->waitForDone();
    for (int i = 0; i < 20; ++i) {
        QCoreApplication::processEvents();
    }
    EXPECT_FALSE(nothingLeft());
    EXPECT_FALSE(m_pStem->findHotcueByIndex(1));
    ASSERT_TRUE(storeOffset(dbConnection(), m_stem, m_original, 0.0, 0.99));
    m_pFollower->catchUp();
    ASSERT_TRUE(waitFor([&] { return nothingLeft(); }));
    EXPECT_NEAR(10, at(m_pStem, 1), 0.001);
}

// Songs without a stem, or whose stem is simply lost, leave no notes behind.
TEST_F(StemOnDriveTest, OnlyStemsOnTheDriveAreRemembered) {
    QSqlQuery query(dbConnection());
    ASSERT_TRUE(query.exec(QStringLiteral("UPDATE track_locations SET fs_deleted = 1 "
                                          "WHERE filename LIKE '%.stem.%'")));
    addCue(m_pOriginal, 1, 10);
    m_pFollower->shareHotcues(m_pOriginal, {1}, false);
    EXPECT_TRUE(nothingLeft());
}
