#include <gtest/gtest.h>

#include <QDomDocument>
#include <QFile>
#include <QImage>
#include <QVBoxLayout>
#include <gsl/pointers>
#include <memory>

#include "control/controlindicatortimer.h"
#include "control/controlobject.h"
#include "database/mixxxdb.h"
#include "effects/effectsmanager.h"
#include "engine/enginemixer.h"
#include "library/coverartcache.h"
#include "library/library.h"
#include "library/library_prefs.h"
#include "library/trackcollectionmanager.h"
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
