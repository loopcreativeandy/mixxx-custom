#include "library/crowdrating/crowdratingsession.h"

#include <gtest/gtest.h>

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSqlDatabase>
#include <QSqlQuery>

#include "control/controlobject.h"
#include "library/crowdrating/crowdratingstore.h"
#include "library/library_prefs.h"
#include "mixer/playerinfo.h"
#include "test/mixxxtest.h"
#include "track/track.h"

namespace {

const QString kDeck1 = QStringLiteral("[Channel1]");
const QString kDeck2 = QStringLiteral("[Channel2]");

} // namespace

class CrowdRatingSessionTest : public MixxxTest {
  protected:
    void SetUp() override {
        for (const char* item : {"num_decks", "num_samplers", "num_preview_decks"}) {
            m_controls.push_back(std::make_unique<ControlObject>(
                    ConfigKey(QStringLiteral("[App]"), QString::fromLatin1(item))));
        }
        ControlObject::set(ConfigKey(QStringLiteral("[App]"), QStringLiteral("num_decks")), 2);
        m_controls.push_back(std::make_unique<ControlObject>(
                ConfigKey(QStringLiteral("[Master]"), QStringLiteral("crossfader"))));
        for (const QString& group : {kDeck1, kDeck2}) {
            for (const char* item :
                    {"play",
                            "volume",
                            "pregain",
                            "mute",
                            "orientation",
                            "playposition",
                            "duration"}) {
                m_controls.push_back(std::make_unique<ControlObject>(
                        ConfigKey(group, QString::fromLatin1(item))));
            }
            ControlObject::set(ConfigKey(group, "pregain"), 1.0);
            ControlObject::set(ConfigKey(group, "orientation"), 1.0); // centre
            ControlObject::set(ConfigKey(group, "duration"), 200.0);
        }
        // Another suite may have left one behind that was made on first use,
        // without these controls: it would see 0 decks.
        PlayerInfo::destroy();
        PlayerInfo::create();
        m_pSession = std::make_unique<CrowdRatingSession>(config(), nullptr);

        m_pTrackA = Track::newDummy(QStringLiteral("/music/a.mp3"), TrackId(QVariant(11)));
        m_pTrackA->setArtist(QStringLiteral("Artist A"));
        m_pTrackA->setTitle(QStringLiteral("Title A"));
        m_pTrackB = Track::newDummy(QStringLiteral("/music/b.mp3"), TrackId(QVariant(22)));
        m_pTrackB->setTitle(QStringLiteral("Title B"));

        m_filePath = QDir(config()->getSettingsPath()).filePath("crowd_test.jsonl");
        QFile::remove(m_filePath);
    }

    void TearDown() override {
        m_pSession.reset();
        PlayerInfo::destroy();
        m_controls.clear();
    }

    void play(const QString& group, double volume) {
        ControlObject::set(ConfigKey(group, "play"), volume > 0 ? 1.0 : 0.0);
        ControlObject::set(ConfigKey(group, "volume"), volume);
    }

    void press(const char* item) {
        const ConfigKey key(QStringLiteral("[CrowdRating]"), QString::fromLatin1(item));
        ControlObject::set(key, 1.0);
        ControlObject::set(key, 0.0);
    }

    double tint(const QString& group) {
        return ControlObject::get(ConfigKey(group, "crowd_rating"));
    }

    QList<QJsonObject> entries() {
        QList<QJsonObject> result;
        QFile file(m_filePath);
        EXPECT_TRUE(file.open(QIODevice::ReadOnly | QIODevice::Text));
        while (!file.atEnd()) {
            result.append(QJsonDocument::fromJson(file.readLine()).object());
        }
        return result;
    }

    static QString eqGroup(const QString& group) {
        return QStringLiteral("[EqualizerRack1_%1_Effect1]").arg(group);
    }

    void addEqControls() {
        for (const QString& group : {kDeck1, kDeck2}) {
            for (const char* item : {"enabled",
                         "parameter1",
                         "parameter2",
                         "parameter3",
                         "button_parameter1",
                         "button_parameter2",
                         "button_parameter3"}) {
                const ConfigKey key(eqGroup(group), QString::fromLatin1(item));
                m_controls.push_back(std::make_unique<ControlObject>(key));
                ControlObject::set(key, key.item.startsWith(QStringLiteral("button")) ? 0.0 : 1.0);
            }
        }
    }

    void startWithBothDecksUp() {
        ASSERT_TRUE(m_pSession->startSession(QStringLiteral("Fusion Waves"),
                QStringLiteral("Fusion"),
                m_filePath,
                false));
        PlayerInfo::instance().setTrackInfo(kDeck1, m_pTrackA);
        PlayerInfo::instance().setTrackInfo(kDeck2, m_pTrackB);
        play(kDeck1, 1.0);
        play(kDeck2, 1.0);
    }

    std::vector<std::unique_ptr<ControlObject>> m_controls;
    std::unique_ptr<CrowdRatingSession> m_pSession;
    TrackPointer m_pTrackA;
    TrackPointer m_pTrackB;
    QString m_filePath;
};

TEST_F(CrowdRatingSessionTest, RatesLoudestDeckAndTintsIt) {
    ASSERT_TRUE(m_pSession->startSession(QStringLiteral("Fusion Waves"),
            QStringLiteral("Fusion"), m_filePath, false));
    PlayerInfo::instance().setTrackInfo(kDeck1, m_pTrackA);
    PlayerInfo::instance().setTrackInfo(kDeck2, m_pTrackB);
    play(kDeck1, 0.3);
    play(kDeck2, 1.0);
    ControlObject::set(ConfigKey(kDeck2, "playposition"), 0.5);

    press("rate_plus");
    EXPECT_EQ(0.0, tint(kDeck1));
    EXPECT_EQ(1.0, tint(kDeck2));

    // Contradicting press: logged too, the tint follows the latest one.
    press("rate_minus");
    EXPECT_EQ(2.0, tint(kDeck2));

    const auto log = entries();
    ASSERT_EQ(3, log.size());
    EXPECT_EQ("session_start", log[0]["kind"].toString());
    EXPECT_EQ("Fusion Waves", log[0]["event"].toString());
    EXPECT_EQ("Fusion", log[0]["style"].toString());
    EXPECT_EQ("Fusion", log[1]["style"].toString());
    EXPECT_FALSE(log[0]["t"].toString().isEmpty());
    EXPECT_EQ("plus", log[1]["kind"].toString());
    EXPECT_EQ(2, log[1]["deck"].toInt());
    EXPECT_EQ(22, log[1]["track_id"].toInt());
    EXPECT_EQ("Title B", log[1]["title"].toString());
    // getLocation(), not the literal: Windows makes "/music/b.mp3" absolute ("D:/music/b.mp3").
    EXPECT_EQ(m_pTrackB->getLocation(), log[1]["path"].toString());
    EXPECT_EQ(100.0, log[1]["pos_s"].toDouble());
    EXPECT_EQ("control", log[1]["source"].toString());
    EXPECT_EQ("minus", log[2]["kind"].toString());
}

TEST_F(CrowdRatingSessionTest, NothingAudibleOrNoSessionWritesNothing) {
    PlayerInfo::instance().setTrackInfo(kDeck1, m_pTrackA);
    play(kDeck1, 1.0);
    press("rate_plus"); // no session yet
    ASSERT_TRUE(m_pSession->startSession(QStringLiteral("Test"), QStringLiteral("Zouk"), m_filePath, false));
    play(kDeck1, 0.0);
    press("rate_plus"); // nothing audible
    EXPECT_EQ(1, entries().size());
    EXPECT_EQ(0.0, tint(kDeck1));
}

TEST_F(CrowdRatingSessionTest, LogsPlayAfterThirtyAudibleSeconds) {
    ASSERT_TRUE(m_pSession->startSession(QStringLiteral("Test"), QStringLiteral("Zouk"), m_filePath, false));
    PlayerInfo::instance().setTrackInfo(kDeck1, m_pTrackA);
    play(kDeck1, 1.0);
    m_pSession->advance(29 * 1000);
    EXPECT_EQ(1, entries().size());
    // Faded out: does not count.
    play(kDeck1, 0.05);
    m_pSession->advance(10 * 1000);
    EXPECT_EQ(1, entries().size());
    play(kDeck1, 1.0);
    m_pSession->advance(1000);
    auto log = entries();
    ASSERT_EQ(2, log.size());
    EXPECT_EQ("play", log[1]["kind"].toString());
    EXPECT_EQ(1, log[1]["deck"].toInt());
    EXPECT_EQ("Artist A", log[1]["artist"].toString());
    EXPECT_FALSE(log[1]["audible_since"].toString().isEmpty());
    // Only once per load.
    m_pSession->advance(60 * 1000);
    EXPECT_EQ(2, entries().size());
    // A reload counts again.
    PlayerInfo::instance().setTrackInfo(kDeck1, m_pTrackA);
    m_pSession->advance(30 * 1000);
    EXPECT_EQ(3, entries().size());
}

TEST_F(CrowdRatingSessionTest, MenuRatingAndResumeRestoresTint) {
    ASSERT_TRUE(m_pSession->startSession(QStringLiteral("Test"), QStringLiteral("Zouk"), m_filePath, false));
    m_pSession->rateTracks({m_pTrackA}, CrowdRatingSession::Kind::Neutral);
    m_pSession->endSession();
    auto log = entries();
    ASSERT_EQ(3, log.size());
    EXPECT_EQ("neutral", log[1]["kind"].toString());
    EXPECT_EQ("menu", log[1]["source"].toString());
    EXPECT_EQ("session_end", log[2]["kind"].toString());

    // Loading the rated track tints the deck only while a session runs.
    PlayerInfo::instance().setTrackInfo(kDeck1, m_pTrackA);
    EXPECT_EQ(0.0, tint(kDeck1));
    ASSERT_TRUE(m_pSession->startSession(QStringLiteral("Test"), QStringLiteral("Zouk"), m_filePath, true));
    EXPECT_EQ(3.0, tint(kDeck1));
    EXPECT_EQ("session_resume", entries().constLast()["kind"].toString());
    PlayerInfo::instance().setTrackInfo(kDeck1, m_pTrackB);
    EXPECT_EQ(0.0, tint(kDeck1));
}

// Live-set safety: a rating press and a timer tick must stay far below a frame.
TEST_F(CrowdRatingSessionTest, PressAndTickAreCheap) {
    ASSERT_TRUE(m_pSession->startSession(QStringLiteral("Bench"),
            QStringLiteral("Zouk"), m_filePath, false));
    PlayerInfo::instance().setTrackInfo(kDeck1, m_pTrackA);
    PlayerInfo::instance().setTrackInfo(kDeck2, m_pTrackB);
    play(kDeck1, 1.0);
    play(kDeck2, 0.5);
    constexpr int kRuns = 1000;
    QElapsedTimer timer;
    timer.start();
    for (int i = 0; i < kRuns; ++i) {
        press("rate_plus");
    }
    const qint64 pressNs = timer.nsecsElapsed() / kRuns;
    timer.restart();
    for (int i = 0; i < kRuns; ++i) {
        m_pSession->advance(1); // never reaches 30 s: pure per-tick cost
    }
    const qint64 tickNs = timer.nsecsElapsed() / kRuns;
    qInfo() << "CROWD_BENCH press" << pressNs / 1000.0 << "us, tick" << tickNs / 1000.0 << "us";
    EXPECT_EQ(kRuns + 1, entries().size());
    EXPECT_LT(pressNs, 2 * 1000 * 1000); // < 2 ms
    EXPECT_LT(tickNs, 100 * 1000);       // < 0.1 ms
}

// andy-custom CP221: a deck muted with its mute button is not what the room hears.
TEST_F(CrowdRatingSessionTest, MutedDeckIsNotRated) {
    ASSERT_TRUE(m_pSession->startSession(QStringLiteral("Fusion Waves"),
            QStringLiteral("Fusion"),
            m_filePath,
            false));
    PlayerInfo::instance().setTrackInfo(kDeck1, m_pTrackA);
    PlayerInfo::instance().setTrackInfo(kDeck2, m_pTrackB);
    play(kDeck1, 0.5);
    play(kDeck2, 1.0);
    ControlObject::set(ConfigKey(kDeck2, "mute"), 1.0);

    press("rate_plus");
    EXPECT_EQ(1.0, tint(kDeck1));
    EXPECT_EQ(0.0, tint(kDeck2));
    // 40 s muted: not logged as played, the audible one is
    m_pSession->advance(40 * 1000);
    int playedB = 0;
    const auto allEntries = entries();
    for (const auto& entry : allEntries) {
        if (entry["track_id"].toInt() == 22) {
            playedB++;
        }
    }
    EXPECT_EQ(0, playedB);
    // the grid approval follows the same rule
    EXPECT_EQ(0, m_pSession->playingDeckForShortcut());
}

// andy-custom CP223: in a blend with both faders up, the deck with its bass
// killed is not the one that gets the rating. Same for Ctrl+Shift+K.
TEST_F(CrowdRatingSessionTest, KilledBassIsQuieterInABlend) {
    addEqControls();
    startWithBothDecksUp();
    // equally loud: the lower deck, like everywhere else
    press("rate_plus");
    EXPECT_EQ(1.0, tint(kDeck1));
    EXPECT_EQ(0.0, tint(kDeck2));
    EXPECT_EQ(0, m_pSession->playingDeckForShortcut());

    ControlObject::set(ConfigKey(eqGroup(kDeck1), "button_parameter1"), 1.0);
    press("rate_minus");
    EXPECT_EQ(1.0, tint(kDeck1));
    EXPECT_EQ(2.0, tint(kDeck2));
    EXPECT_EQ(1, m_pSession->playingDeckForShortcut());

    // the other way round
    ControlObject::set(ConfigKey(eqGroup(kDeck1), "button_parameter1"), 0.0);
    ControlObject::set(ConfigKey(eqGroup(kDeck2), "parameter1"), 0.1);
    EXPECT_EQ(0, m_pSession->playingDeckForShortcut());
}

// CP223: the stem faders count too, and a stem file with all stems down is
// silent: no rating, not logged as played.
TEST_F(CrowdRatingSessionTest, StemsDownIsSilent) {
    m_controls.push_back(std::make_unique<ControlObject>(
            ConfigKey(kDeck2, QStringLiteral("stem_count"))));
    const auto stemGroup = [](int stem) {
        return QStringLiteral("[Channel2_Stem%1]").arg(stem);
    };
    for (int stem = 1; stem <= 4; ++stem) {
        for (const char* item : {"volume", "mute"}) {
            m_controls.push_back(std::make_unique<ControlObject>(
                    ConfigKey(stemGroup(stem), QString::fromLatin1(item))));
        }
        ControlObject::set(ConfigKey(stemGroup(stem), "volume"), 1.0);
    }
    ControlObject::set(ConfigKey(kDeck2, "stem_count"), 4);
    startWithBothDecksUp();
    ControlObject::set(ConfigKey(kDeck1, "volume"), 0.5);
    EXPECT_EQ(1, m_pSession->playingDeckForShortcut());

    // only the vocals left: quieter than the other deck at half volume
    for (int stem = 1; stem <= 3; ++stem) {
        ControlObject::set(ConfigKey(stemGroup(stem), "volume"), 0.0);
    }
    press("rate_plus");
    EXPECT_EQ(1.0, tint(kDeck1));
    EXPECT_EQ(0.0, tint(kDeck2));

    ControlObject::set(ConfigKey(stemGroup(4), "mute"), 1.0);
    m_pSession->advance(40 * 1000);
    const auto allEntries = entries();
    for (const auto& entry : allEntries) {
        EXPECT_NE(22, entry["track_id"].toInt());
    }
}

// CP223: a gig started with Practice still on would count no plays at all.
TEST_F(CrowdRatingSessionTest, StartingALiveSessionSwitchesPracticeOff) {
    const ConfigKey& practice = mixxx::library::prefs::kHistoryPracticeModeConfigKey;
    m_controls.push_back(std::make_unique<ControlObject>(practice));
    ControlObject::set(practice, 1.0);
    ASSERT_TRUE(m_pSession->startSession(QStringLiteral("Fusion Waves"),
            QStringLiteral("Fusion"),
            m_filePath,
            false));
    EXPECT_EQ(0.0, ControlObject::get(practice));
}

// andy-custom IDEA-29 step 4: Ctrl+Shift+K picks the playing deck, loudest if several.
TEST(CrowdRatingPickDeckTest, PlayingDeckLoudestIfSeveral) {
    using C = CrowdRatingSession::DeckCandidate;
    // nothing loaded / nothing playing
    EXPECT_EQ(-1, CrowdRatingSession::pickPlayingDeck({}));
    EXPECT_EQ(-1, CrowdRatingSession::pickPlayingDeck({C{true, false, 0}, C{true, false, 0}}));
    // the only playing deck wins even when it's only in the headphones (gain 0)
    EXPECT_EQ(1, CrowdRatingSession::pickPlayingDeck({C{true, false, 0}, C{true, true, 0}}));
    // several play → the loudest on the main mix
    EXPECT_EQ(0, CrowdRatingSession::pickPlayingDeck({C{true, true, 0.9}, C{true, true, 0.2}}));
    EXPECT_EQ(2,
            CrowdRatingSession::pickPlayingDeck(
                    {C{true, true, 0}, C{true, false, 1.0}, C{true, true, 0.5}}));
    // tie → the lower deck; a playing deck without a track doesn't count
    EXPECT_EQ(0, CrowdRatingSession::pickPlayingDeck({C{true, true, 0.5}, C{true, true, 0.5}}));
    EXPECT_EQ(1, CrowdRatingSession::pickPlayingDeck({C{false, true, 1.0}, C{true, true, 0.1}}));
}

TEST_F(CrowdRatingSessionTest, ApproveShortcutTargetsThePlayingDeck) {
    // no live session needed for the approve key
    PlayerInfo::instance().setTrackInfo(kDeck1, m_pTrackA);
    PlayerInfo::instance().setTrackInfo(kDeck2, m_pTrackB);
    EXPECT_EQ(-1, m_pSession->playingDeckForShortcut());
    EXPECT_EQ(nullptr, m_pSession->deckTrack(-1));
    // deck 2 alone, volume down (checking in the headphones) → still deck 2
    ControlObject::set(ConfigKey(kDeck2, "play"), 1.0);
    ControlObject::set(ConfigKey(kDeck2, "volume"), 0.0);
    EXPECT_EQ(1, m_pSession->playingDeckForShortcut());
    EXPECT_EQ(m_pTrackB, m_pSession->deckTrack(1));
    // deck 1 on the main mix too → the loudest = deck 1
    play(kDeck1, 0.8);
    EXPECT_EQ(0, m_pSession->playingDeckForShortcut());
    EXPECT_EQ(m_pTrackA, m_pSession->deckTrack(0));
}

// andy-custom CP205 (IDEA-30/31): the press rule.
TEST(CrowdRatingPressRuleTest, DoublePressUpgradesNearPressReplaces) {
    namespace cr = mixxx::crowdrating;
    using L = cr::Level;
    cr::PreviousPress none;
    // first press: a new rating
    auto d = cr::decidePress(none, L::Plus, 60.0, 1000);
    EXPECT_EQ(L::Plus, d.level);
    EXPECT_FALSE(d.replacesPrevious);

    cr::PreviousPress prev{true, L::Plus, L::Plus, 60.0, 1000};
    // + again within 2 s → ++, replacing the +
    d = cr::decidePress(prev, L::Plus, 61.5, 2500);
    EXPECT_EQ(L::PlusPlus, d.level);
    EXPECT_TRUE(d.replacesPrevious);
    // exactly 2 s still counts, later not (but still within 20 s song time → replaces)
    EXPECT_EQ(L::PlusPlus, cr::decidePress(prev, L::Plus, 62.0, 3000).level);
    d = cr::decidePress(prev, L::Plus, 63.0, 3001);
    EXPECT_EQ(L::Plus, d.level);
    EXPECT_TRUE(d.replacesPrevious);
    // ++ pressed + again → stays ++ (the key pressed counts, not the level)
    cr::PreviousPress prevUp{true, L::PlusPlus, L::Plus, 60.0, 1000};
    EXPECT_EQ(L::PlusPlus, cr::decidePress(prevUp, L::Plus, 60.5, 1500).level);
    // - after + fast: no upgrade, a correction to -
    d = cr::decidePress(prev, L::Minus, 60.5, 1500);
    EXPECT_EQ(L::Minus, d.level);
    EXPECT_TRUE(d.replacesPrevious);
    cr::PreviousPress prevMinus{true, L::Minus, L::Minus, 60.0, 1000};
    EXPECT_EQ(L::MinusMinus, cr::decidePress(prevMinus, L::Minus, 60.5, 1500).level);
    // neutral twice stays neutral
    cr::PreviousPress prevNeutral{true, L::Neutral, L::Neutral, 60.0, 1000};
    EXPECT_EQ(L::Neutral, cr::decidePress(prevNeutral, L::Neutral, 60.5, 1500).level);
    // 20 s song time still replaces; 20.1 s = a second rating
    EXPECT_TRUE(cr::decidePress(prev, L::Minus, 80.0, 60000).replacesPrevious);
    EXPECT_FALSE(cr::decidePress(prev, L::Minus, 80.1, 60000).replacesPrevious);
    EXPECT_FALSE(cr::decidePress(prev, L::Minus, 39.9, 60000).replacesPrevious);
    // unknown position: only the double press replaces
    EXPECT_FALSE(cr::decidePress(prev, L::Minus, -1, 60000).replacesPrevious);
    cr::PreviousPress prevNoPos{true, L::Plus, L::Plus, -1, 1000};
    EXPECT_TRUE(cr::decidePress(prevNoPos, L::Plus, -1, 1500).replacesPrevious);
}

TEST(CrowdRatingPressRuleTest, KindsAndTints) {
    namespace cr = mixxx::crowdrating;
    using L = cr::Level;
    const struct {
        L level;
        const char* kind;
        double tint;
    } cases[] = {
            {L::PlusPlus, "plus2", 4},
            {L::Plus, "plus", 1},
            {L::Neutral, "neutral", 3},
            {L::Minus, "minus", 2},
            {L::MinusMinus, "minus2", 5},
    };
    for (const auto& c : cases) {
        EXPECT_EQ(QString::fromLatin1(c.kind), cr::kindName(c.level));
        EXPECT_EQ(c.tint, cr::tintValue(c.level));
        L parsed = L::Neutral;
        EXPECT_TRUE(cr::levelFromKind(QString::fromLatin1(c.kind), &parsed));
        EXPECT_EQ(c.level, parsed);
    }
    L parsed;
    EXPECT_FALSE(cr::levelFromKind(QStringLiteral("play"), &parsed));
    EXPECT_FALSE(cr::levelFromKind(QStringLiteral("session_start"), &parsed));
}

TEST_F(CrowdRatingSessionTest, DoublePressAndPositionRatings) {
    ASSERT_TRUE(m_pSession->startSession(QStringLiteral("Harbour"),
            QStringLiteral("Zouk"), m_filePath, false));
    PlayerInfo::instance().setTrackInfo(kDeck1, m_pTrackA);
    play(kDeck1, 1.0);
    ControlObject::set(ConfigKey(kDeck1, "playposition"), 0.1); // 20 s of 200

    press("rate_plus");
    press("rate_plus"); // within 2 s → ++
    EXPECT_EQ(4.0, tint(kDeck1));

    // 40 s later in the song: a second rating, not a correction
    ControlObject::set(ConfigKey(kDeck1, "playposition"), 0.3); // 60 s
    press("rate_minus");
    EXPECT_EQ(2.0, tint(kDeck1));
    press("rate_minus"); // → --
    EXPECT_EQ(5.0, tint(kDeck1));

    const auto log = entries();
    ASSERT_EQ(5, log.size());
    EXPECT_EQ("plus", log[1]["kind"].toString());
    EXPECT_EQ(20.0, log[1]["pos_s"].toDouble());
    EXPECT_FALSE(log[1].contains("replaces_t"));
    EXPECT_EQ("plus2", log[2]["kind"].toString());
    EXPECT_EQ(log[1]["t"].toString(), log[2]["replaces_t"].toString());
    EXPECT_EQ("minus", log[3]["kind"].toString());
    EXPECT_EQ(60.0, log[3]["pos_s"].toDouble());
    EXPECT_FALSE(log[3].contains("replaces_t"));
    EXPECT_EQ("minus2", log[4]["kind"].toString());
    EXPECT_EQ(log[3]["t"].toString(), log[4]["replaces_t"].toString());

    // a reload starts fresh: + right after is NOT upgraded / replacing
    PlayerInfo::instance().setTrackInfo(kDeck1, m_pTrackA);
    press("rate_minus");
    const auto log2 = entries();
    EXPECT_EQ("minus", log2.last()["kind"].toString());
    EXPECT_FALSE(log2.last().contains("replaces_t"));

    // resume restores ++ / -- tints
    m_pSession->rateTracks({m_pTrackB}, CrowdRatingSession::Kind::PlusPlus);
    m_pSession->endSession();
    PlayerInfo::instance().setTrackInfo(kDeck2, m_pTrackB);
    ASSERT_TRUE(m_pSession->startSession(QStringLiteral("Harbour"),
            QStringLiteral("Zouk"), m_filePath, true));
    EXPECT_EQ(4.0, tint(kDeck2));
}

TEST(CrowdRatingStoreTest, AddReadRemove) {
    namespace cr = mixxx::crowdrating;
    const QString connection = QStringLiteral("crowd_rating_store_test");
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connection);
        db.setDatabaseName(QStringLiteral(":memory:"));
        ASSERT_TRUE(db.open());
        {
            cr::Store store(db);
            ASSERT_EQ(&store, cr::Store::instance());
            const TrackId track(QVariant(7));
            int changes = 0;
            QObject::connect(&store, &cr::Store::changed, [&changes, track](TrackId id) {
                EXPECT_EQ(track, id);
                ++changes;
            });
            const QDateTime t1 = QDateTime::fromString(
                    QStringLiteral("2026-12-12T21:00:00.000"), Qt::ISODateWithMs);
            const qint64 a = store.add(track, 20.5, cr::Level::Minus, "Harbour", "Zouk", t1);
            const qint64 b = store.add(track, 170.0, cr::Level::PlusPlus, "Harbour", "Zouk",
                    t1.addSecs(150));
            const qint64 c = store.add(track, -1, cr::Level::Neutral, "Harbour", "Zouk",
                    t1.addSecs(200));
            EXPECT_GE(a, 0);
            EXPECT_EQ(3, changes);
            auto marks = store.marks(track);
            ASSERT_EQ(3, marks.size());
            EXPECT_EQ(20.5, marks[0].posS);
            EXPECT_EQ(cr::Level::Minus, marks[0].level);
            EXPECT_EQ("Harbour", marks[0].event);
            EXPECT_EQ(t1, marks[0].time);
            EXPECT_EQ(cr::Level::PlusPlus, marks[1].level);
            EXPECT_EQ(-1.0, marks[2].posS); // menu rating: no position
            EXPECT_TRUE(store.remove(track, b));
            marks = store.marks(track);
            ASSERT_EQ(2, marks.size());
            EXPECT_EQ(a, marks[0].id);
            EXPECT_EQ(c, marks[1].id);
            EXPECT_TRUE(store.marks(TrackId(QVariant(8))).isEmpty());
            // no official table touched: only ours exists
            QSqlQuery query(db);
            ASSERT_TRUE(query.exec(QStringLiteral(
                    "SELECT name FROM sqlite_master WHERE type = 'table' "
                    "AND name NOT LIKE 'sqlite_%'")));
            QStringList tables;
            while (query.next()) {
                tables << query.value(0).toString();
            }
            EXPECT_EQ(QStringList{QStringLiteral("andy_crowd_ratings")}, tables);
        }
        EXPECT_EQ(nullptr, cr::Store::instance());
        db.close();
    }
    QSqlDatabase::removeDatabase(connection);
}
