#include <gtest/gtest.h>

#include <QDomDocument>
#include <QFile>
#include <QImage>
#include <QSqlError>
#include <QSqlQuery>
#include <QVBoxLayout>
#include <gsl/pointers>
#include <memory>

#include "control/controlindicatortimer.h"
#include "control/controlobject.h"
#include "database/mixxxdb.h"
#include "effects/effectsmanager.h"
#include "engine/enginemixer.h"
#include "library/coverartcache.h"
#include "library/crowdrating/crowdratingsession.h"
#include "library/externaldrive.h"
#include "library/library.h"
#include "library/library_prefs.h"
#include "library/trackcollection.h"
#include "library/trackcollectionmanager.h"
#include "library/trackset/setlogfeature.h"
#include "library/trackset/smartplaylist/smartplaylistfeature.h"
#include "library/treeitemmodel.h"
#include "mixer/playerinfo.h"
#include "mixer/playermanager.h"
#include "preferences/dialog/dlgpreflibrary.h"
#include "recording/recordingmanager.h"
#include "skin/legacy/skincontext.h"
#include "skin/legacy/tooltips.h"
#include "soundio/soundmanager.h"
#include "test/mixxxdbtest.h"
#include "test/mixxxtest.h"
#include "test/soundsourceproviderregistration.h"
#include "track/track.h"
#include "widget/wpushbutton.h"
#include "widget/wwidgetgroup.h"

using mixxx::library::prefs::kExternalDriveModeConfigKey;
using mixxx::library::prefs::kHistoryPracticeModeConfigKey;

// andy-custom CP220 (audit 2026-12-24, part 8: windows, skins, settings).

class WindowSettingsTest : public MixxxTest {};

// Andy: a rated deck is tinted. Also right after a skin change in a live
// session, when the rating is there before the deck's widgets are.
TEST_F(WindowSettingsTest, RatedDeckStaysTintedAfterASkinChange) {
    WWidgetGroup deck;
    deck.setLayout(new QVBoxLayout(&deck));
    deck.layout()->setContentsMargins(0, 0, 0, 0);
    deck.setTint(4); // worked excellently: green
    auto* pChild = new QWidget(&deck);
    pChild->setAutoFillBackground(true);
    QPalette palette = pChild->palette();
    palette.setColor(QPalette::Window, Qt::black);
    pChild->setPalette(palette);
    deck.addWidget(pChild);
    deck.resize(100, 100);

    const QImage image = deck.grab().toImage();
    EXPECT_GT(image.pixelColor(image.width() / 2, image.height() / 2).green(), 30);
}

TEST_F(WindowSettingsTest, UnsyncedHasItsSidebarIcon) {
    EXPECT_TRUE(QFile::exists(QStringLiteral(":/images/library/ic_library_unsynced.svg")));
}

TEST_F(WindowSettingsTest, HotcueBankButtonHasATooltip) {
    const Tooltips tooltips;
    EXPECT_FALSE(tooltips.tooltipForId(QStringLiteral("andy_hotcue_bank")).isEmpty());
}

// The button next to the search box, in both LateNight colour schemes.
TEST_F(WindowSettingsTest, StemSearchModeButtonIsReadable) {
    ControlObject touchShift(ConfigKey("[Controls]", "touch_shift"));
    SkinContext context(config(), "test");
    for (const QString& scheme : {QStringLiteral("palemoon"), QStringLiteral("classic")}) {
        QFile style(config()->getResourcePath() +
                QStringLiteral("skins/LateNight/style_%1.qss").arg(scheme));
        ASSERT_TRUE(style.open(QIODevice::ReadOnly));
        QDomDocument doc;
        ASSERT_TRUE(doc.setContent(QStringLiteral(
                "<PushButton><NumberStates>1</NumberStates><State><Number>0</Number>"
                "<Text>STEMS</Text></State></PushButton>")));
        WPushButton button;
        button.setObjectName(QStringLiteral("StemSearchMode"));
        button.setup(doc.documentElement(), context);
        button.setStyleSheet(QString::fromUtf8(style.readAll()));
        button.ensurePolished();
        EXPECT_GT(button.palette().color(QPalette::ButtonText).lightness(), 100)
                << qPrintable(scheme);
    }
}

namespace {
void deleteTrack(Track* pTrack) {
    // no main event loop in unit tests
    delete pTrack;
}
} // namespace

// The real library with its preferences page (same setup as PlayerManagerTest).
class LibraryPreferencesTest : public MixxxDbTest, SoundSourceProviderRegistration {
  protected:
    LibraryPreferencesTest()
            : MixxxDbTest(true) {
    }

    void SetUp() override {
        auto pChannelHandleFactory = std::make_shared<ChannelHandleFactory>();
        m_pEffectsManager = std::make_shared<EffectsManager>(m_pConfig, pChannelHandleFactory);
        m_pEngine = std::make_shared<EngineMixer>(m_pConfig,
                "[Master]",
                m_pEffectsManager.get(),
                pChannelHandleFactory,
                true);
        m_pSoundManager = std::make_shared<SoundManager>(m_pConfig, m_pEngine.get());
        m_pControlIndicatorTimer = std::make_shared<mixxx::ControlIndicatorTimer>(nullptr);
        m_pEngine->registerNonEngineChannelSoundIO(gsl::make_not_null(m_pSoundManager.get()));
        CoverArtCache::createInstance();
        m_pPlayerManager = std::make_shared<PlayerManager>(m_pConfig,
                m_pSoundManager.get(),
                m_pEffectsManager.get(),
                m_pEngine.get());
        m_pPlayerManager->addConfiguredDecks();
        PlayerInfo::create();
        m_pEffectsManager->setup();
        const auto dbConnection = mixxx::DbConnectionPooled(dbConnectionPooler());
        ASSERT_TRUE(MixxxDb::initDatabaseSchema(dbConnection));
        m_pTrackCollectionManager = std::make_unique<TrackCollectionManager>(
                nullptr, m_pConfig, dbConnectionPooler(), deleteTrack);
        m_pRecordingManager = std::make_shared<RecordingManager>(m_pConfig, m_pEngine.get());
        m_pLibrary = std::make_shared<Library>(nullptr,
                m_pConfig,
                dbConnectionPooler(),
                m_pTrackCollectionManager.get(),
                m_pPlayerManager.get(),
                m_pRecordingManager.get());
        m_pPlayerManager->bindToLibrary(m_pLibrary.get());
    }

    void TearDown() override {
        CoverArtCache::destroy();
    }

    ~LibraryPreferencesTest() override {
        m_pSoundManager.reset();
        m_pPlayerManager.reset();
        PlayerInfo::destroy();
        m_pLibrary.reset();
        m_pRecordingManager.reset();
        m_pEngine.reset();
        m_pEffectsManager.reset();
        m_pTrackCollectionManager.reset();
        m_pControlIndicatorTimer.reset();
    }

    bool practiceModeSaved() const {
        return m_pConfig->getValue(kHistoryPracticeModeConfigKey, false);
    }

    std::shared_ptr<EffectsManager> m_pEffectsManager;
    std::shared_ptr<mixxx::ControlIndicatorTimer> m_pControlIndicatorTimer;
    std::shared_ptr<EngineMixer> m_pEngine;
    std::shared_ptr<SoundManager> m_pSoundManager;
    std::shared_ptr<PlayerManager> m_pPlayerManager;
    std::unique_ptr<TrackCollectionManager> m_pTrackCollectionManager;
    std::shared_ptr<RecordingManager> m_pRecordingManager;
    std::shared_ptr<Library> m_pLibrary;
};

// Andy switches Practice in the skin settings. If Preferences happens to be
// open, its next Apply / OK must not switch it back.
TEST_F(LibraryPreferencesTest, ApplyKeepsPracticeSwitchedMeanwhile) {
    ControlObject::set(kHistoryPracticeModeConfigKey, 1.0);
    DlgPrefLibrary page(nullptr, m_pConfig, m_pLibrary);
    page.slotUpdate(); // Preferences opened while practicing

    ControlObject::set(kHistoryPracticeModeConfigKey, 0.0); // the gig starts
    ASSERT_FALSE(practiceModeSaved());
    page.slotApply();
    EXPECT_FALSE(practiceModeSaved());
    EXPECT_EQ(0.0, ControlObject::get(kHistoryPracticeModeConfigKey));

    ControlObject::set(kHistoryPracticeModeConfigKey, 1.0);
    page.slotApply();
    EXPECT_TRUE(practiceModeSaved());
}

// CP234: the same for the external drive switch, in the real skin settings file too.
TEST_F(LibraryPreferencesTest, ExternalDriveSwitchIsInSkinSettingsAndPreferences) {
    ExternalDrive::Hooks hooks;
    hooks.volumes = [] { return QList<mixxx::externaldrive::Volume>{}; };
    hooks.pickFolder = [](const QString&) { return QString(); };
    hooks.askChooseOther = [](const QString&) { return false; };
    hooks.showError = [](const QString&) {};
    hooks.musicDirs = [] { return QStringList{}; };
    m_pLibrary->externalDrive()->setHooks(hooks);

    DlgPrefLibrary page(nullptr, m_pConfig, m_pLibrary);
    page.slotUpdate();
    ControlObject::set(kExternalDriveModeConfigKey, 1.0); // skin settings
    page.slotApply();
    EXPECT_TRUE(m_pConfig->getValue(kExternalDriveModeConfigKey, false));
    ControlObject::set(kExternalDriveModeConfigKey, 0.0);
    page.slotApply();
    EXPECT_FALSE(m_pConfig->getValue(kExternalDriveModeConfigKey, true));

    QFile skinSettings(m_pConfig->getResourcePath() +
            QStringLiteral("skins/LateNight/skin_settings.xml"));
    ASSERT_TRUE(skinSettings.open(QIODevice::ReadOnly));
    QDomDocument doc;
    const QByteArray content = skinSettings.readAll();
    ASSERT_TRUE(doc.setContent(content));
    EXPECT_EQ(2, content.count("[Library],external_drive_mode</SetVariable>"));
}

// andy-custom CP223: the live set rules with the real library behind them.
class LibrarySetTest : public LibraryPreferencesTest {
  protected:
    /// A library row; the file doesn't have to exist.
    TrackPointer addTrack(const QString& fileName) {
        const QString directory = getTestDataDir().path();
        const QSqlDatabase db = m_pTrackCollectionManager->internalCollection()->database();
        QSqlQuery location(db);
        location.prepare(QStringLiteral(
                "INSERT INTO track_locations "
                "(location, filename, directory, filesize, fs_deleted, needs_verification) "
                "VALUES (:location, :filename, :directory, 1, 0, 0)"));
        location.bindValue(":location", QString(directory + QChar('/') + fileName));
        location.bindValue(":filename", fileName);
        location.bindValue(":directory", directory);
        EXPECT_TRUE(location.exec()) << qPrintable(location.lastError().text());
        QSqlQuery library(db);
        library.prepare(QStringLiteral(
                "INSERT INTO library (artist, title, location, duration, mixxx_deleted, "
                "datetime_added, timesplayed, played) "
                "VALUES ('Artist', :title, :location, 180, 0, '2026-01-01T00:00:00', 0, 0)"));
        library.bindValue(":title", fileName);
        library.bindValue(":location", location.lastInsertId());
        EXPECT_TRUE(library.exec()) << qPrintable(library.lastError().text());
        return m_pTrackCollectionManager->getTrackById(TrackId(library.lastInsertId()));
    }

    static void force(const QString& group, const char* item, double value) {
        const ConfigKey key(group, QString::fromLatin1(item));
        ControlObject* pControl = ControlObject::getControl(key);
        ASSERT_NE(nullptr, pControl) << qPrintable(key.group + key.item);
        pControl->forceSet(value);
    }
};

// The key smart playlists use the deck people hear: with both faders up, the
// one whose bass is killed is not it.
TEST_F(LibrarySetTest, KeyPlaylistsFollowTheAudibleDeck) {
    auto* pFeature = m_pLibrary->findChild<SmartPlaylistFeature*>();
    ASSERT_NE(nullptr, pFeature);
    for (const char* group : {"[Channel1]", "[Channel2]"}) {
        const QString deck = QString::fromLatin1(group);
        force(deck, "track_loaded", 1.0);
        force(deck, "play", 1.0);
        force(deck, "volume", 1.0);
    }
    const auto reference = [](const char* group) {
        return ControlObject::get(ConfigKey(group, "andy_key_reference"));
    };
    const QModelIndex keyExact = pFeature->sidebarModel()->index(0, 0);
    pFeature->activateChild(keyExact);
    EXPECT_EQ(1.0, reference("[Channel1]"));

    force(QStringLiteral("[EqualizerRack1_[Channel1]_Effect1]"), "button_parameter1", 1.0);
    pFeature->activateChild(keyExact);
    EXPECT_EQ(0.0, reference("[Channel1]"));
    EXPECT_EQ(1.0, reference("[Channel2]"));
}

// A crash must not lose the play count and the edits of the song on the deck:
// it is saved when it enters the History, not only when it leaves the deck.
TEST_F(LibrarySetTest, SongIsSavedWhenItEntersTheHistory) {
    const TrackPointer pTrack = addTrack(QStringLiteral("Song.mp3"));
    ASSERT_NE(nullptr, pTrack);
    pTrack->setRating(4);
    auto* pHistory = m_pLibrary->findChild<SetlogFeature*>();
    ASSERT_NE(nullptr, pHistory);
    ASSERT_TRUE(QMetaObject::invokeMethod(
            pHistory, "slotPlayingTrackChanged", Q_ARG(TrackPointer, pTrack)));

    QSqlQuery query(m_pTrackCollectionManager->internalCollection()->database());
    query.prepare(QStringLiteral("SELECT timesplayed, rating FROM library WHERE id = :id"));
    query.bindValue(":id", pTrack->getId().toVariant());
    ASSERT_TRUE(query.exec() && query.next());
    EXPECT_EQ(1, query.value(0).toInt());
    EXPECT_EQ(4, query.value(1).toInt());
}

// A stem file and its original are one song: rated on one, the deck with the
// other is tinted too, the later rating wins.
TEST_F(LibrarySetTest, RatingShowsOnStemAndOriginal) {
    const TrackPointer pOriginal = addTrack(QStringLiteral("Artist - Song.mp3"));
    const TrackPointer pStem = addTrack(QStringLiteral("Artist - Song.stem.m4a"));
    ASSERT_TRUE(pOriginal && pStem);
    CrowdRatingSession session(m_pConfig, nullptr);
    ASSERT_TRUE(session.startSession(QStringLiteral("Harbour"),
            QStringLiteral("Zouk"),
            getTestDataDir().filePath(QStringLiteral("halves.jsonl")),
            false));
    const auto tint = [] {
        return ControlObject::get(ConfigKey("[Channel1]", "crowd_rating"));
    };
    PlayerInfo::instance().setTrackInfo(QStringLiteral("[Channel1]"), pOriginal);
    EXPECT_EQ(0.0, tint());
    session.rateTracks({pStem}, CrowdRatingSession::Kind::Plus);
    EXPECT_EQ(1.0, tint());
    session.rateTracks({pOriginal}, CrowdRatingSession::Kind::Minus);
    EXPECT_EQ(2.0, tint());
    // loaded after the rating
    PlayerInfo::instance().setTrackInfo(QStringLiteral("[Channel1]"), nullptr);
    EXPECT_EQ(0.0, tint());
    PlayerInfo::instance().setTrackInfo(QStringLiteral("[Channel1]"), pStem);
    EXPECT_EQ(2.0, tint());
    PlayerInfo::instance().setTrackInfo(QStringLiteral("[Channel1]"), nullptr);
}
