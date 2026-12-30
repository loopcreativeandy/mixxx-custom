#include "library/library.h"

#include <QApplication>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QJsonObject>
#include <QLabel>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QSqlQuery>
#include <QSqlError>
#include <QCheckBox>
#include <QProgressDialog>
#include <QVBoxLayout>

#include "control/controlobject.h"
#include "control/controlpushbutton.h"
#include "controllers/keyboard/keyboardeventfilter.h"
#include "library/analysis/analysisfeature.h"
#include "library/autodj/autodjfeature.h"
#include "library/banshee/bansheefeature.h"
#include "library/browse/browsefeature.h"
#ifdef __ENGINEPRIME__
#include "library/export/libraryexporter.h"
#endif
#include "library/externaldrive.h"
#include "library/externaltrackcollection.h"
#include "library/itunes/itunesfeature.h"
#include "library/library_prefs.h"
#include "library/librarycontrol.h"
#include "library/libraryfeature.h"
#include "library/mixxxlibraryfeature.h"
#include "library/recording/recordingfeature.h"
#include "library/rekordbox/rekordboxfeature.h"
#include "library/rhythmbox/rhythmboxfeature.h"
#include "library/serato/seratofeature.h"
#include "library/sidebarmodel.h"
#include "library/trackcollection.h"
#include "library/trackcollectionmanager.h"
#include "library/trackmodel.h"
#include "library/trackset/crate/cratefeature.h"
#include "library/trackset/playlistfeature.h"
#include "library/trackset/setlogfeature.h"
#include "library/trackset/smartplaylist/smartplaylistfeature.h"
#include "library/similarity/similarityindex.h"
#include "library/chorusslots.h"
#include "library/startcue.h"
#include "library/stemoriginal.h"
#include "library/trackset/similar/similarfeature.h"
#include "library/lyrics/lyricsindex.h"
#include "library/lyrics/lyricwordsloader.h"
#include "library/lyrics/timedlyrics.h"
#include "library/trackset/lyrics/lyricsfeature.h"
#include "library/trackset/unsynced/unsyncedfeature.h"
#include "library/boxsync/boxsync.h"
#include "library/bargrid/bargridstore.h"
#include "track/bargrid.h"
#include "library/bpmapproval/bpmapproval.h"
#include "library/crowdrating/crowdratingstore.h"
#include "library/dao/playlistdao.h"
#include "library/drivestems.h"
#include "library/stempairfollower.h"
#include "library/stemretire.h"
#include "library/trackedits/dlgtagtracks.h"
#include "library/trackedits/trackeditlog.h"
#include "library/traktor/traktorfeature.h"
#include "mixer/playermanager.h"
#include "mixer/playerinfo.h"
#include "moc_library.cpp"
#include "track/track.h"
#include "util/assert.h"
#include "util/logger.h"
#include "util/sandbox.h"
#include "widget/wlibrary.h"
#include "widget/wlibrarysidebar.h"
#include "widget/wsearchlineedit.h"
#include "widget/wtracktableview.h"

namespace {

const mixxx::Logger kLogger("Library");

} // namespace

using namespace mixxx::library::prefs;

// This is the name which we use to register the WTrackTableView with the
// WLibrary
const QString Library::m_sTrackViewName = QString("WTrackTableView");

// The default row height of the library.
const int Library::kDefaultRowHeightPx = 20;

Library::Library(
        QObject* parent,
        UserSettingsPointer pConfig,
        mixxx::DbConnectionPoolPtr pDbConnectionPool,
        TrackCollectionManager* pTrackCollectionManager,
        PlayerManager* pPlayerManager,
        RecordingManager* pRecordingManager)
        : QObject(parent),
          m_pConfig(pConfig),
          m_pDbConnectionPool(std::move(pDbConnectionPool)),
          m_pTrackCollectionManager(pTrackCollectionManager),
          m_pSidebarModel(make_parented<SidebarModel>(this)),
          m_pLibraryControl(make_parented<LibraryControl>(this)),
          m_pLibraryWidget(nullptr),
          m_pMixxxLibraryFeature(nullptr),
          m_pPlaylistFeature(nullptr),
          m_pCrateFeature(nullptr),
          m_pAnalysisFeature(nullptr) {
    qRegisterMetaType<LibraryRemovalType>("LibraryRemovalType");

    m_pKeyNotation.reset(
            new ControlObject(mixxx::library::prefs::kKeyNotationConfigKey));

    // andy-custom: stem search mode, read by BaseTrackCache::filterAndSort().
    // Persistent; skin binds it in the library search bar + skin settings.
    m_pStemSearchMode = std::make_unique<ControlPushButton>(
            ConfigKey(QStringLiteral("[Library]"), QStringLiteral("stem_search_mode")),
            true);
    m_pStemSearchMode->setButtonMode(mixxx::control::ButtonMode::Toggle);
    m_pStemSearchMode->setStates(3);
    connect(m_pStemSearchMode.get(),
            &ControlObject::valueChanged,
            this,
            &Library::refreshSearch);

    // andy-custom CP170 (D3): practice mode switch for the skin settings (top rows,
    // next to Zouk / Fusion). Same key as Preferences > Library > Session History;
    // the config is the truth SetlogFeature reads, so write it on every change.
    m_pPracticeMode = std::make_unique<ControlPushButton>(
            mixxx::library::prefs::kHistoryPracticeModeConfigKey);
    m_pPracticeMode->setButtonMode(mixxx::control::ButtonMode::Toggle);
    m_pPracticeMode->set(m_pConfig->getValue(
                                 mixxx::library::prefs::kHistoryPracticeModeConfigKey,
                                 mixxx::library::prefs::kHistoryPracticeModeDefault)
                    ? 1.0
                    : 0.0);
    connect(m_pPracticeMode.get(),
            &ControlObject::valueChanged,
            this,
            [this](double value) {
                m_pConfig->setValue(mixxx::library::prefs::kHistoryPracticeModeConfigKey,
                        value > 0.0);
                qInfo() << "CP170 practice mode" << (value > 0.0 ? "on" : "off");
            });

    // andy-custom CP234: before the skin loads, its settings have the switch.
    m_pExternalDrive = new ExternalDrive(
            m_pConfig,
            [this] {
                QStringList dirs;
                const auto rootDirs =
                        m_pTrackCollectionManager->internalCollection()->loadRootDirs();
                for (const mixxx::FileInfo& dir : rootDirs) {
                    dirs.append(dir.location());
                }
                return dirs;
            },
            this);
    // andy-custom CP235: the library follows the drive.
    connect(m_pExternalDrive,
            &ExternalDrive::changed,
            this,
            &Library::slotExternalDriveChanged);
    connect(m_pTrackCollectionManager,
            &TrackCollectionManager::driveStemsUpdated,
            this,
            &Library::slotDriveStemsUpdated);

    connect(m_pTrackCollectionManager,
            &TrackCollectionManager::libraryScanFinished,
            this,
            &Library::slotRefreshLibraryModels);

    // andy-custom CP162 (IDEA-27): approved-BPM table + cache (own table, created here).
    m_pBpmApproval = new mixxx::bpmapproval::Store(
            m_pTrackCollectionManager->internalCollection()->database(), this);
    // andy-custom CP205 (IDEA-30/31): crowd ratings with song position (own table).
    m_pCrowdRatings = new mixxx::crowdrating::Store(
            m_pTrackCollectionManager->internalCollection()->database(), this);
    // andy-custom (IDEA-29): bar grid table (ONEs, Not 4/4, grid approval) + cache.
    m_pBarGrid = new mixxx::bargrid::Store(
            m_pTrackCollectionManager->internalCollection()->database(), this);
    // andy-custom IDEA-36: stem <-> original follow each other's grid / key / approval.
    m_pStemPairFollower = new mixxx::stempair::Follower(
            m_pTrackCollectionManager->internalCollection()->database(),
            m_pTrackCollectionManager,
            this);

    // TODO(rryan) -- turn this construction / adding of features into a static
    // method or something -- CreateDefaultLibrary
    m_pMixxxLibraryFeature = new MixxxLibraryFeature(
            this,
            m_pConfig);
    addFeature(m_pMixxxLibraryFeature);
#ifdef __ENGINEPRIME__
    connect(m_pMixxxLibraryFeature,
            &MixxxLibraryFeature::exportLibrary,
            this,
            &Library::exportLibrary,
            Qt::DirectConnection /* signal-to-signal */);
#endif

    m_pAutoDJFeature = new AutoDJFeature(this, m_pConfig, pPlayerManager);
    addFeature(m_pAutoDJFeature);

    m_pPlaylistFeature = new PlaylistFeature(this, UserSettingsPointer(m_pConfig));
    addFeature(m_pPlaylistFeature);
#ifdef __ENGINEPRIME__
    connect(m_pPlaylistFeature,
            &PlaylistFeature::exportAllPlaylists,
            this,
            &Library::exportLibrary, // signal-to-signal
            Qt::DirectConnection);
    connect(m_pPlaylistFeature,
            &PlaylistFeature::exportPlaylist,
            this,
            &Library::exportPlaylist, // signal-to-signal
            Qt::DirectConnection);
#endif

    m_pCrateFeature = new CrateFeature(this, m_pConfig);
    addFeature(m_pCrateFeature);
#ifdef __ENGINEPRIME__
    connect(m_pCrateFeature,
            &CrateFeature::exportAllCrates,
            this,
            &Library::exportLibrary, // signal-to-signal
            Qt::DirectConnection);
    connect(m_pCrateFeature,
            &CrateFeature::exportCrate,
            this,
            &Library::exportCrate, // signal-to-signal
            Qt::DirectConnection);
#endif

    // andy-custom: saved searches that re-evaluate on open. Sits right after
    // crates so the three track-set roots are neighbours in the sidebar.
    m_pSmartPlaylistFeature = new SmartPlaylistFeature(this, m_pConfig);
    addFeature(m_pSmartPlaylistFeature);

    // andy-custom: nearest neighbours of a track, read from an external index. The
    // index object is shared with WTrackMenu, which needs to know whether a track can
    // be a seed before it offers the action.
    m_pSimilarityIndex = std::make_unique<SimilarityIndex>(m_pConfig);
    m_pSimilarityIndex->setTrackCollectionManager(m_pTrackCollectionManager);
    m_pSimilarFeature = new SimilarFeature(this, m_pConfig, m_pSimilarityIndex.get());
    addFeature(m_pSimilarFeature);

    // andy-custom CP148: lyrics search, read from lyrics.sqlite next to the music.
    m_pLyricsIndex = std::make_unique<LyricsIndex>(m_pConfig);
    m_pLyricsIndex->setTrackCollectionManager(m_pTrackCollectionManager);
    m_pLyricsFeature = new LyricsFeature(this, m_pConfig, m_pLyricsIndex.get());
    addFeature(m_pLyricsFeature);
    // andy-custom CP242: the sung words at the waveform, from the same file.
    connect(&PlayerInfo::instance(),
            &PlayerInfo::trackChanged,
            new LyricWordsLoader(m_pConfig, m_pTrackCollectionManager, this),
            &LyricWordsLoader::slotTrackChanged);
    // andy-custom CP248: which songs have them, for the search and the smart playlists.
    new TimedLyrics(m_pConfig, m_pTrackCollectionManager, this);

    // andy-custom CP152: songs tagged in Mixxx (Ctrl+T) that the box hasn't confirmed.
    m_pUnsyncedFeature = new UnsyncedFeature(this, m_pConfig);
    addFeature(m_pUnsyncedFeature);

    m_pBrowseFeature = new BrowseFeature(
            this, m_pConfig, pRecordingManager);
    connect(m_pBrowseFeature,
            &BrowseFeature::scanLibrary,
            m_pTrackCollectionManager,
            &TrackCollectionManager::startLibraryScan);
    connect(m_pTrackCollectionManager,
            &TrackCollectionManager::libraryScanStarted,
            m_pBrowseFeature,
            &BrowseFeature::slotLibraryScanStarted);
    connect(m_pTrackCollectionManager,
            &TrackCollectionManager::libraryScanFinished,
            m_pBrowseFeature,
            &BrowseFeature::slotLibraryScanFinished);
    addFeature(m_pBrowseFeature);

    addFeature(new RecordingFeature(this, m_pConfig, pRecordingManager));

    addFeature(new SetlogFeature(this, UserSettingsPointer(m_pConfig)));

    m_pAnalysisFeature = new AnalysisFeature(this, m_pConfig);
    connect(m_pPlaylistFeature,
            &PlaylistFeature::analyzeTracks,
            m_pAnalysisFeature,
            &AnalysisFeature::analyzeTracks);
    connect(m_pCrateFeature,
            &CrateFeature::analyzeTracks,
            m_pAnalysisFeature,
            &AnalysisFeature::analyzeTracks);
    connect(this,
            &Library::analyzeTracks,
            m_pAnalysisFeature,
            &AnalysisFeature::analyzeTracks);
    addFeature(m_pAnalysisFeature);
    // Suspend a batch analysis while an ad-hoc analysis of
    // loaded tracks is in progress and resume it afterwards.
    connect(pPlayerManager,
            &PlayerManager::trackAnalyzerProgress,
            this,
            &Library::onPlayerManagerTrackAnalyzerProgress);
    connect(pPlayerManager,
            &PlayerManager::trackAnalyzerIdle,
            this,
            &Library::onPlayerManagerTrackAnalyzerIdle);
    connect(m_pAnalysisFeature,
            &AnalysisFeature::trackProgress,
            this,
            &Library::onTrackAnalyzerProgress);

    // iTunes and Rhythmbox should be last until we no longer have an obnoxious
    // messagebox popup when you select them. (This forces you to reach for your
    // mouse or keyboard if you're using MIDI control and you scroll through them...)
    if (RhythmboxFeature::isSupported() &&
            m_pConfig->getValue(
                    ConfigKey(kConfigGroup, "ShowRhythmboxLibrary"), true)) {
        addFeature(new RhythmboxFeature(this, m_pConfig));
    }
    if (m_pConfig->getValue(
                ConfigKey(kConfigGroup, "ShowBansheeLibrary"), true)) {
        BansheeFeature::prepareDbPath(m_pConfig);
        if (BansheeFeature::isSupported()) {
            addFeature(new BansheeFeature(this, m_pConfig));
        }
    }
    if (ITunesFeature::isSupported() &&
            m_pConfig->getValue(
                    ConfigKey(kConfigGroup, "ShowITunesLibrary"), true)) {
        addFeature(new ITunesFeature(this, m_pConfig));
    }
    if (TraktorFeature::isSupported() &&
            m_pConfig->getValue(
                    ConfigKey(kConfigGroup, "ShowTraktorLibrary"), true)) {
        addFeature(new TraktorFeature(this, m_pConfig));
    }

    // TODO(XXX) Rekordbox feature added persistently as the only way to enable it to
    // dynamically appear/disappear when correctly prepared removable devices
    // are mounted/unmounted would be to have some form of timed thread to check
    // periodically. Not ideal performance wise.
    if (m_pConfig->getValue(
                ConfigKey(kConfigGroup, "ShowRekordboxLibrary"), true)) {
        addFeature(new RekordboxFeature(this, m_pConfig));
    }

    if (m_pConfig->getValue(
                ConfigKey(kConfigGroup, "ShowSeratoLibrary"), true)) {
        addFeature(new SeratoFeature(this, m_pConfig));
    }

    for (const auto& externalTrackCollection : m_pTrackCollectionManager->externalCollections()) {
        auto* feature = externalTrackCollection->newLibraryFeature(this, m_pConfig);
        if (feature) {
            kLogger.info() << "Adding library feature for"
                           << externalTrackCollection->name();
            addFeature(feature);
        } else {
            kLogger.info() << "Library feature for"
                           << externalTrackCollection->name()
                           << "is not available";
        }
    }

    // On startup we need to check if all of the user's library folders are
    // accessible to us. If the user is using a database from <1.12.0 with
    // sandboxing then we will need them to give us permission.
    const auto rootDirs = m_pTrackCollectionManager->internalCollection()->loadRootDirs();
    for (mixxx::FileInfo dirInfo : rootDirs) {
        if (!dirInfo.exists() || !dirInfo.isDir()) {
            kLogger.warning()
                    << "Skipping access check for missing or invalid directory"
                    << dirInfo;
            continue;
        }
        if (Sandbox::askForAccess(&dirInfo)) {
            kLogger.info()
                    << "Access to directory"
                    << dirInfo
                    << "from sandbox granted";
        } else {
            kLogger.warning()
                    << "Access to directory"
                    << dirInfo
                    << "from sandbox denied";
        }
    }

    m_iTrackTableRowHeight = m_pConfig->getValue(
            ConfigKey(kConfigGroup, "RowHeight"), kDefaultRowHeightPx);
    QString fontStr =
            m_pConfig->getValueString(ConfigKey(kConfigGroup, "Font"));
    if (!fontStr.isEmpty()) {
        m_trackTableFont.fromString(fontStr);
    } else {
        m_trackTableFont = QApplication::font();
    }

    m_editMetadataSelectedClick = m_pConfig->getValue(
            kEditMetadataSelectedClickConfigKey,
            kEditMetadataSelectedClickDefault);
}

Library::~Library() = default;

TrackCollectionManager* Library::trackCollectionManager() const {
    // Cannot be implemented inline due to forward declarations
    return m_pTrackCollectionManager;
}

namespace {
class TrackAnalysisSchedulerEnvironmentImpl final : public TrackAnalysisSchedulerEnvironment {
  public:
    explicit TrackAnalysisSchedulerEnvironmentImpl(const Library* pLibrary)
            : m_pLibrary(pLibrary) {
        DEBUG_ASSERT(m_pLibrary);
    }
    ~TrackAnalysisSchedulerEnvironmentImpl() final = default;

    TrackPointer loadTrackById(TrackId trackId) const final {
        return m_pLibrary->trackCollectionManager()->getTrackById(trackId);
    }

  private:
    // TODO: Use std::shared_ptr or std::weak_ptr instead of a plain pointer?
    const Library* const m_pLibrary;
};
} // namespace

TrackAnalysisScheduler::Pointer Library::createTrackAnalysisScheduler(
        int numWorkerThreads,
        AnalyzerModeFlags modeFlags) const {
    return TrackAnalysisScheduler::createInstance(
            std::make_unique<const TrackAnalysisSchedulerEnvironmentImpl>(this),
            numWorkerThreads,
            m_pDbConnectionPool,
            m_pConfig,
            modeFlags);
}

void Library::stopPendingTasks() {
    if (m_pAnalysisFeature) {
        m_pAnalysisFeature->stopAnalysis();
    }
    m_pBrowseFeature->releaseBrowseThread();
}

void Library::bindSearchboxWidget(WSearchLineEdit* pSearchboxWidget) {
    connect(pSearchboxWidget,
            &WSearchLineEdit::search,
            this,
            &Library::search);
    connect(this,
            &Library::disableSearch,
            pSearchboxWidget,
            &WSearchLineEdit::slotDisableSearch);
    connect(this,
            &Library::restoreSearch,
            pSearchboxWidget,
            &WSearchLineEdit::slotRestoreSearch);
    connect(this,
            &Library::refreshSearch,
            pSearchboxWidget,
            &WSearchLineEdit::slotRefreshSearch);
    connect(this,
            &Library::setTrackTableFont,
            pSearchboxWidget,
            &WSearchLineEdit::slotSetFont);
    emit setTrackTableFont(m_trackTableFont);
    m_pLibraryControl->bindSearchboxWidget(pSearchboxWidget);
    connect(pSearchboxWidget,
            &WSearchLineEdit::setLibraryFocus,
            m_pLibraryControl,
            &LibraryControl::setLibraryFocus);
    connect(pSearchboxWidget,
            &WSearchLineEdit::searchInTracksRequested,
            this,
            &Library::slotSwitchToTracks);
    // andy-custom CP148: ♪ button / Ctrl+G.
    connect(pSearchboxWidget,
            &WSearchLineEdit::lyricsSearchRequested,
            m_pLyricsFeature,
            &LyricsFeature::slotPromptForQuery);
    // andy-custom CP170 (D1): the ♪ button only inside the Lyrics view.
    connect(this,
            &Library::lyricsViewActiveChanged,
            pSearchboxWidget,
            &WSearchLineEdit::slotSetLyricsButtonVisible);
    pSearchboxWidget->slotSetLyricsButtonVisible(m_lyricsViewActive);
}

void Library::setLyricsViewActive(bool active) {
    if (active == m_lyricsViewActive) {
        return;
    }
    m_lyricsViewActive = active;
    emit lyricsViewActiveChanged(active);
}

void Library::slotSwitchToTracks() {
    VERIFY_OR_DEBUG_ASSERT(m_pMixxxLibraryFeature) {
        return;
    }
    // Same path as searchTracksInCollection(), minus the search: the
    // sidebar's default selection is Tracks.
    emit switchToView(m_sTrackViewName);
    m_pSidebarModel->activateDefaultSelection();
}

void Library::bindSidebarWidget(WLibrarySidebar* pSidebarWidget) {
    m_pLibraryControl->bindSidebarWidget(pSidebarWidget);

    // Setup the sources view
    pSidebarWidget->setModel(m_pSidebarModel);
    connect(m_pSidebarModel,
            &SidebarModel::selectIndex,
            pSidebarWidget,
            &WLibrarySidebar::selectIndex);
    connect(pSidebarWidget,
            &WLibrarySidebar::pressed,
            m_pSidebarModel,
            &SidebarModel::pressed);
    connect(pSidebarWidget,
            &WLibrarySidebar::clicked,
            m_pSidebarModel,
            &SidebarModel::clicked);
    // Lazy model: Let triangle symbol increment the model
    connect(pSidebarWidget,
            &WLibrarySidebar::expanded,
            m_pSidebarModel,
            &SidebarModel::doubleClicked);
    // Let features track their expansion state
    connect(pSidebarWidget,
            &WLibrarySidebar::collapsed,
            m_pSidebarModel,
            &SidebarModel::collapsed);

    connect(pSidebarWidget,
            &WLibrarySidebar::rightClicked,
            m_pSidebarModel,
            &SidebarModel::rightClicked);
    connect(pSidebarWidget,
            &WLibrarySidebar::renameItem,
            m_pSidebarModel,
            &SidebarModel::renameItem);
    connect(pSidebarWidget,
            &WLibrarySidebar::deleteItem,
            m_pSidebarModel,
            &SidebarModel::deleteItem);

    connect(pSidebarWidget,
            &WLibrarySidebar::setLibraryFocus,
            m_pLibraryControl,
            &LibraryControl::setLibraryFocus);

    pSidebarWidget->slotSetFont(m_trackTableFont);
    connect(this,
            &Library::setTrackTableFont,
            pSidebarWidget,
            &WLibrarySidebar::slotSetFont);

    for (const auto& feature : std::as_const(m_features)) {
        feature->bindSidebarWidget(pSidebarWidget);
    }
}

void Library::bindLibraryWidget(
        WLibrary* pLibraryWidget, KeyboardEventFilter* pKeyboard) {
    m_pLibraryWidget = pLibraryWidget;
    WTrackTableView* pTrackTableView = new WTrackTableView(m_pLibraryWidget,
            m_pConfig,
            this,
            m_pLibraryWidget->getTrackTableBackgroundColorOpacity());
    pTrackTableView->installEventFilter(pKeyboard);
    connect(this,
            &Library::showTrackModel,
            pTrackTableView,
            &WTrackTableView::loadTrackModel);
    connect(this,
            &Library::pasteFromSidebar,
            m_pLibraryWidget,
            &WLibrary::pasteFromSidebar);
    connect(pTrackTableView,
            &WTrackTableView::loadTrack,
            this,
            &Library::slotLoadTrack);
    connect(pTrackTableView,
            &WTrackTableView::loadTrackToPlayer,
            this,
            &Library::slotLoadTrackToPlayer);
    m_pLibraryWidget->registerView(m_sTrackViewName, pTrackTableView);

    connect(m_pLibraryWidget,
            &WLibrary::setLibraryFocus,
            m_pLibraryControl,
            &LibraryControl::setLibraryFocus);
    connect(this,
            &Library::switchToView,
            m_pLibraryWidget,
            &WLibrary::switchToView);
    connect(this,
            &Library::saveModelState,
            pTrackTableView,
            &WTrackTableView::slotSaveCurrentViewState);
    connect(this,
            &Library::restoreModelState,
            pTrackTableView,
            &WTrackTableView::slotRestoreCurrentViewState);
    connect(this,
            &Library::selectTrack,
            m_pLibraryWidget,
            &WLibrary::slotSelectTrackInActiveTrackView);
    connect(pTrackTableView,
            &WTrackTableView::trackSelected,
            this,
            &Library::trackSelected);

    connect(this,
            &Library::setTrackTableFont,
            pTrackTableView,
            &WTrackTableView::setTrackTableFont);
    connect(this,
            &Library::setTrackTableRowHeight,
            pTrackTableView,
            &WTrackTableView::setTrackTableRowHeight);
    connect(this,
            &Library::setSelectedClick,
            pTrackTableView,
            &WTrackTableView::setSelectedClick);

    m_pLibraryControl->bindLibraryWidget(m_pLibraryWidget, pKeyboard);

    connect(m_pLibraryControl,
            &LibraryControl::showHideTrackMenu,
            pTrackTableView,
            &WTrackTableView::slotShowHideTrackMenu);
    connect(pTrackTableView,
            &WTrackTableView::trackMenuVisible,
            m_pLibraryControl,
            &LibraryControl::slotUpdateTrackMenuControl);

    for (const auto& feature : std::as_const(m_features)) {
        feature->bindLibraryWidget(m_pLibraryWidget, pKeyboard);
    }

    // Set the current font and row height on all the WTrackTableViews that were
    // just connected to us.
    emit setTrackTableFont(m_trackTableFont);
    emit setTrackTableRowHeight(m_iTrackTableRowHeight);
    emit setSelectedClick(m_editMetadataSelectedClick);
}

void Library::addFeature(LibraryFeature* feature) {
    VERIFY_OR_DEBUG_ASSERT(feature) {
        return;
    }
    m_features.push_back(feature);
    m_pSidebarModel->addLibraryFeature(feature);
    connect(feature,
            &LibraryFeature::pasteFromSidebar,
            this,
            &Library::pasteFromSidebar);
    connect(feature,
            &LibraryFeature::showTrackModel,
            this,
            &Library::slotShowTrackModel);
    connect(feature,
            &LibraryFeature::switchToView,
            this,
            &Library::slotSwitchToView);
    connect(feature,
            &LibraryFeature::loadTrack,
            this,
            &Library::slotLoadTrack);
    connect(feature,
            &LibraryFeature::loadTrackToPlayer,
            this,
            &Library::slotLoadTrackToPlayer);
    connect(feature,
            &LibraryFeature::restoreSearch,
            this,
            &Library::restoreSearch); // forward signal
    connect(feature,
            &LibraryFeature::disableSearch,
            this,
            &Library::disableSearch); // forward signal
    connect(feature,
            &LibraryFeature::enableCoverArtDisplay,
            this,
            &Library::enableCoverArtDisplay);
    connect(feature,
            &LibraryFeature::trackSelected,
            this,
            &Library::trackSelected);
    connect(feature,
            &LibraryFeature::saveModelState,
            this,
            &Library::saveModelState);
    connect(feature,
            &LibraryFeature::restoreModelState,
            this,
            &Library::restoreModelState);
}

void Library::onPlayerManagerTrackAnalyzerProgress(
        TrackId /*trackId*/, AnalyzerProgress /*analyzerProgress*/) {
    if (m_pAnalysisFeature) {
        m_pAnalysisFeature->suspendAnalysis();
    }
}

void Library::onPlayerManagerTrackAnalyzerIdle() {
    if (m_pAnalysisFeature) {
        m_pAnalysisFeature->resumeAnalysis();
    }
}

void Library::slotShowTrackModel(QAbstractItemModel* model) {
    // qDebug() << "Library::slotShowTrackModel" << model;
    TrackModel* trackModel = dynamic_cast<TrackModel*>(model);
    VERIFY_OR_DEBUG_ASSERT(trackModel) {
        return;
    }
    emit showTrackModel(model);
    emit switchToView(m_sTrackViewName);
    emit restoreSearch(trackModel->currentSearch());
    setLyricsViewActive(m_pLyricsFeature && m_pLyricsFeature->isLyricsModel(model));
}

void Library::slotSwitchToView(const QString& view) {
    // qDebug() << "Library::slotSwitchToView" << view;
    emit switchToView(view);
    // The track view's model decides in slotShowTrackModel(); any other view is
    // the Lyrics view only if it is the Lyrics root page.
    if (view != m_sTrackViewName) {
        setLyricsViewActive(LyricsFeature::isLyricsRootView(view));
    }
}

void Library::slotLoadTrack(TrackPointer pTrack) {
    emit loadTrack(pTrack);
}

void Library::slotLoadLocationToPlayer(const QString& location, const QString& group, bool play) {
    auto trackRef = TrackRef::fromFilePath(location);
    TrackPointer pTrack = m_pTrackCollectionManager->getOrAddTrack(trackRef);
    if (pTrack) {
#ifdef __STEM__
        emit loadTrackToPlayer(pTrack, group, mixxx::StemChannelSelection(), play);
#else
        emit loadTrackToPlayer(pTrack, group, play);
#endif
    }
}

#ifdef __STEM__
void Library::slotLoadTrackToPlayer(TrackPointer pTrack,
        const QString& group,
        mixxx::StemChannelSelection stemMask,
        bool play) {
    emit loadTrackToPlayer(pTrack, group, stemMask, play);
}
#else
void Library::slotLoadTrackToPlayer(
        TrackPointer pTrack, const QString& group, bool play) {
    emit loadTrackToPlayer(pTrack, group, play);
}
#endif

void Library::slotRefreshLibraryModels() {
    m_pMixxxLibraryFeature->refreshLibraryModels();
    m_pAnalysisFeature->refreshLibraryModels();
}

void Library::slotExternalDriveChanged() {
    if (m_pExternalDrive->isSearching()) {
        return;
    }
    const QString musicPath = m_pExternalDrive->drive().musicPath;
    if (m_driveMusicPath != musicPath) {
        m_driveMusicPath = musicPath;
        mixxx::externaldrive::setMusicPathInUse(musicPath);
        m_pTrackCollectionManager->setExternalDrive(musicPath);
    }
}

void Library::slotDriveStemsUpdated(const DriveStemsSummary& summary) {
    // CP237: before anything he does with a stem that has just come back.
    if (m_pStemPairFollower) {
        m_pStemPairFollower->catchUp();
    }
    if (summary.isUnknownLayout && !m_isDriveLayoutUnknown) {
        QStringList names;
        const auto rootDirs = m_pTrackCollectionManager->internalCollection()->loadRootDirs();
        for (const mixxx::FileInfo& dir : rootDirs) {
            names.append(QFileInfo(dir.location()).fileName());
        }
        m_pExternalDrive->say(tr("The folder on the external drive isn't built like "
                                 "one of your music folders (%1)")
                                      .arg(names.join(QStringLiteral(", "))),
                true);
    }
    // The last message after adding stems doesn't know about the folders.
    if (summary.numAdded == 0) {
        m_isDriveLayoutUnknown = summary.isUnknownLayout;
    }
    // Below that it is done before the message could be read.
    constexpr int kManyStems = 20;
    if (summary.numToAdd >= kManyStems) {
        m_pExternalDrive->say(
                tr("Adding %1 new stems from the external drive...").arg(summary.numToAdd),
                false);
    }
    if (summary.numAdded > 0) {
        m_pExternalDrive->say(
                tr("%n new stem(s) from the external drive", nullptr, summary.numAdded), false);
    }
    if (summary.numMovedOnDrive > 0) { // CP249
        m_pExternalDrive->say(tr("%n stem(s) on the external drive moved like on this computer",
                                      nullptr,
                                      summary.numMovedOnDrive),
                false);
    }
    if (summary.numNotMovedOnDrive > 0) {
        m_pExternalDrive->say(
                tr("%n stem(s) on the external drive could not be moved like on this computer, "
                   "tried again next time",
                        nullptr,
                        summary.numNotMovedOnDrive),
                true);
    }
    if (summary.numChanged == 0 && summary.numAdded == 0) {
        return;
    }
    slotRefreshLibraryModels();
    // An open playlist or crate
    WTrackTableView* pView =
            m_pLibraryWidget ? m_pLibraryWidget->getCurrentTrackTableView() : nullptr;
    if (auto* pTrackModel = pView ? dynamic_cast<TrackModel*>(pView->model()) : nullptr) {
        pTrackModel->select();
    }
}

void Library::slotCreatePlaylist() {
    m_pPlaylistFeature->slotCreatePlaylist();
}

TrackPointerList Library::selectedTracksForShortcut(QWidget** ppView) const {
    // The track table that has focus (main library or the side pane), else the
    // library's current one: shortcuts also work while the search box has focus.
    WTrackTableView* pView = nullptr;
    for (QWidget* pWidget = QApplication::focusWidget(); pWidget && !pView;
            pWidget = pWidget->parentWidget()) {
        pView = qobject_cast<WTrackTableView*>(pWidget);
    }
    if (!pView && m_pLibraryWidget) {
        pView = m_pLibraryWidget->getCurrentTrackTableView();
    }
    if (ppView) {
        *ppView = pView;
    }
    TrackPointerList tracks;
    if (!pView) {
        return tracks;
    }
    const QList<TrackId> ids = pView->getSelectedTrackIds();
    for (const TrackId& id : ids) {
        if (TrackPointer pTrack = m_pTrackCollectionManager->getTrackById(id)) {
            tracks.append(pTrack);
        }
    }
    return tracks;
}

namespace {

/// andy-custom: the "preview first" dialog of the one-off library jobs
/// (CP178 Sync Stems, A4 Convert Cue Colours). `pOption` (optional) is shown
/// under the list. True = accepted.
bool confirmPreview(QWidget* pParent,
        const QString& title,
        const QString& intro,
        const QStringList& lines,
        const QString& acceptText,
        QCheckBox* pOption = nullptr) {
    QDialog dialog(pParent);
    dialog.setWindowTitle(title);
    auto* pLayout = new QVBoxLayout(&dialog);
    auto* pLabel = new QLabel(intro, &dialog);
    pLabel->setWordWrap(true);
    pLayout->addWidget(pLabel);
    auto* pList = new QPlainTextEdit(lines.join(QChar('\n')), &dialog);
    pList->setReadOnly(true);
    pList->setLineWrapMode(QPlainTextEdit::NoWrap);
    pList->setMinimumSize(760, 420);
    pLayout->addWidget(pList);
    if (pOption) {
        pOption->setParent(&dialog);
        pLayout->addWidget(pOption);
    }
    // No accept text = only something to read (andy-custom CP225).
    auto* pButtons = new QDialogButtonBox(
            acceptText.isEmpty() ? QDialogButtonBox::Close : QDialogButtonBox::Cancel, &dialog);
    if (!acceptText.isEmpty()) {
        pButtons->addButton(acceptText, QDialogButtonBox::AcceptRole);
    }
    QObject::connect(pButtons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(pButtons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    pLayout->addWidget(pButtons);
    const bool accepted = dialog.exec() == QDialog::Accepted;
    if (pOption) {
        pOption->setParent(nullptr); // the caller still reads it
    }
    return accepted;
}

} // namespace

void Library::slotConvertCueColours() {
    // andy-custom A4 (spec §4, Andy 2026-12-07): his colours meant CHECKED STATUS
    // until now; turn them into marker types once, preview first.
    namespace bg = mixxx::bargrid;
    QWidget* pParent = QApplication::activeWindow();
    const QString title = tr("Convert Cue Colours to Marker Types");
    struct Entry {
        TrackId trackId;
        int hotcue;
        mixxx::CueType type;
        mixxx::RgbColor color;
        QString label;
        QString song;
    };
    QList<Entry> entries;
    {
        QSqlQuery query(m_pTrackCollectionManager->internalCollection()->database());
        query.prepare(QStringLiteral(
                "SELECT c.track_id, c.hotcue, c.type, c.color, c.label, l.artist, l.title "
                "FROM cues c JOIN library l ON l.id = c.track_id "
                "WHERE c.hotcue >= 0 AND l.mixxx_deleted = 0 "
                "ORDER BY l.artist, l.title, c.track_id, c.hotcue"));
        if (!query.exec()) {
            qWarning() << "Convert cue colours: query failed" << query.lastError();
            return;
        }
        while (query.next()) {
            const auto color = mixxx::RgbColor::fromQVariant(query.value(3));
            if (!color) {
                continue;
            }
            entries.append(Entry{TrackId(query.value(0)),
                    query.value(1).toInt(),
                    static_cast<mixxx::CueType>(query.value(2).toInt()),
                    *color,
                    query.value(4).toString(),
                    query.value(5).toString() + QStringLiteral(" - ") +
                            query.value(6).toString()});
        }
    }
    QMap<bg::CueConversion, int> counts;
    QMap<QString, int> leftAlone; // colour → count
    QStringList lines;
    QString lastSong;
    QStringList songParts;
    const auto flushSong = [&]() {
        if (!songParts.isEmpty()) {
            lines.append(lastSong + QStringLiteral(": ") + songParts.join(QStringLiteral(", ")));
        }
        songParts.clear();
    };
    QList<Entry> todo;
    for (const Entry& entry : std::as_const(entries)) {
        const bg::CueConversion conversion =
                bg::planCueConversion(entry.type, entry.color, entry.label, true);
        if (conversion == bg::CueConversion::Nothing) {
            continue;
        }
        ++counts[conversion];
        const QString song = entry.song + QStringLiteral(" #") + entry.trackId.toString();
        if (song != lastSong) {
            flushSong();
            lastSong = song;
        }
        const QString cueName = tr("hotcue %1").arg(entry.hotcue + 1);
        switch (conversion) {
        case bg::CueConversion::ToOne:
            songParts.append(cueName + QStringLiteral(" cyan -> ") + bg::kOneMarker);
            break;
        case bg::CueConversion::ToChecked:
            songParts.append(cueName + tr(" yellow -> orange (checked)"));
            break;
        case bg::CueConversion::ToKeyChange:
            songParts.append(cueName + QStringLiteral(" \"") + entry.label +
                    QStringLiteral("\" -> ") + bg::kKeyChangeMarker);
            break;
        case bg::CueConversion::LeftAlone: {
            const QString colorName = mixxx::RgbColor::toQColor(entry.color).name().toUpper();
            ++leftAlone[colorName];
            songParts.append(cueName + QStringLiteral(" ") + colorName + tr(" left alone"));
            continue; // listed, not converted
        }
        case bg::CueConversion::Nothing:
            break;
        }
        todo.append(entry);
    }
    flushSong();
    if (todo.isEmpty()) {
        QMessageBox::information(pParent, title, tr("Nothing to convert."));
        return;
    }
    QStringList otherColours;
    for (auto it = leftAlone.constBegin(); it != leftAlone.constEnd(); ++it) {
        otherColours.append(QStringLiteral("%1 x%2").arg(it.key()).arg(it.value()));
    }
    const QString intro =
            tr("Your cue colours meant checked status until now. Once, they become marker "
               "types:\n"
               "- cyan cues -> downbeat markers (%1; inside a loop = that loop's downbeat)\n"
               "- yellow cues -> no type, checked = full orange (%2)\n"
               "- \"keychange\" labels -> key-change markers (%3)\n"
               "Orange cues stay as they are (checked). Loops stay as they are (green = "
               "safe loop, white = not checked). Other colours are left alone: %4. Labels "
               "are kept.")
                    .arg(counts.value(bg::CueConversion::ToOne))
                    .arg(counts.value(bg::CueConversion::ToChecked))
                    .arg(counts.value(bg::CueConversion::ToKeyChange))
                    .arg(otherColours.isEmpty() ? tr("none")
                                                : otherColours.join(QStringLiteral(", ")));
    auto* pKeyOption = new QCheckBox(tr("Turn \"keychange\" labels into key-change markers"));
    pKeyOption->setChecked(true);
    const std::unique_ptr<QCheckBox> pKeyOptionOwner(pKeyOption);
    if (!confirmPreview(pParent,
                title,
                intro,
                lines,
                tr("Convert %n cue(s)", "", static_cast<int>(todo.size())),
                pKeyOption)) {
        return;
    }
    const bool keyChangeLabels = pKeyOption->isChecked();

    QProgressDialog progress(tr("Converting cue colours..."),
            tr("Stop"),
            0,
            static_cast<int>(todo.size()),
            pParent);
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(0);
    int converted = 0;
    int done = 0;
    TrackPointer pTrack;
    for (const Entry& entry : std::as_const(todo)) {
        if (progress.wasCanceled()) {
            break;
        }
        if ((done++ % 25) == 0) {
            progress.setValue(done);
            QCoreApplication::processEvents();
        }
        // Through the Track object: decks that have the song loaded see it at once,
        // and Mixxx saves the cues the normal way.
        if (!pTrack || pTrack->getId() != entry.trackId) {
            pTrack = m_pTrackCollectionManager->getTrackById(entry.trackId);
        }
        const CuePointer pCue = pTrack ? pTrack->findHotcueByIndex(entry.hotcue) : CuePointer();
        const bg::CueConversion conversion =
                bg::planCueConversion(entry.type, entry.color, entry.label, keyChangeLabels);
        if (pCue && bg::applyCueConversion(pCue.get(), conversion)) {
            ++converted;
        }
    }
    pTrack.reset();
    progress.setValue(static_cast<int>(todo.size()));
    qInfo() << "Convert cue colours:" << converted << "of" << todo.size() << "cues converted";
    QMessageBox::information(pParent,
            title,
            tr("%1 of %2 cue(s) converted.").arg(converted).arg(todo.size()));
}

void Library::slotSetStartHotcues() {
    // andy-custom IDEA-43 (Andy 2026-12-16): hotcue 1 = the start of the song,
    // as an unchecked start marker. Counts first, then OK.
    namespace sc = mixxx::startcue;
    namespace bg = mixxx::bargrid;
    QWidget* pParent = QApplication::activeWindow();
    const QString title = tr("Set Hotcue 1 to the Song Start");
    struct Song {
        QString name;
        std::optional<double> mainCueFrame;
        std::optional<double> firstSoundFrame;
        bool analysed = false;
        double bpm = 0;
        double sampleRate = 0;
        QSet<int> taken;
        std::optional<double> hotcue1Frame;
        bool hotcue1IsStart = false;
    };
    QHash<TrackId, Song> songs;
    {
        const QSqlDatabase db = m_pTrackCollectionManager->internalCollection()->database();
        QSqlQuery query(db);
        if (!query.exec(QStringLiteral(
                    "SELECT id, artist, title, cuepoint, bpm, samplerate FROM library "
                    "WHERE mixxx_deleted = 0"))) {
            qWarning() << "Set start hotcues: library query failed" << query.lastError();
            return;
        }
        while (query.next()) {
            Song song;
            song.name = query.value(1).toString() + QStringLiteral(" - ") +
                    query.value(2).toString();
            // cuepoint is stored in samples (2 per stereo frame).
            if (!query.value(3).isNull()) {
                song.mainCueFrame = query.value(3).toDouble() / 2.0;
            }
            song.bpm = query.value(4).toDouble();
            song.sampleRate = query.value(5).toDouble();
            songs.insert(TrackId(query.value(0)), song);
        }
        // Hotcues + whether the silence analyzer ran (intro / first-sound cue).
        if (!query.exec(QStringLiteral(
                    "SELECT track_id, hotcue, type, position, label FROM cues "
                    "WHERE hotcue >= 0 OR type IN (6, 8)"))) {
            qWarning() << "Set start hotcues: cues query failed" << query.lastError();
            return;
        }
        while (query.next()) {
            const auto it = songs.find(TrackId(query.value(0)));
            if (it == songs.end()) {
                continue;
            }
            const int type = query.value(2).toInt();
            if (type == static_cast<int>(mixxx::CueType::Intro) ||
                    type == static_cast<int>(mixxx::CueType::N60dBSound)) {
                it->analysed = true;
                if (type == static_cast<int>(mixxx::CueType::N60dBSound)) {
                    it->firstSoundFrame = query.value(3).toDouble() / 2.0;
                }
                continue;
            }
            const int hotcue = query.value(1).toInt();
            it->taken.insert(hotcue);
            if (hotcue == mixxx::kFirstHotCueIndex) {
                it->hotcue1Frame = query.value(3).toDouble() / 2.0;
                it->hotcue1IsStart =
                        bg::hasMarkerKind(query.value(4).toString(), bg::MarkerKind::Start);
            }
        }
    }
    QMap<sc::Action, int> counts;
    QStringList shiftLines;
    QStringList fullLines;
    QList<TrackId> todo;
    int cueElsewhere = 0;
    for (auto it = songs.constBegin(); it != songs.constEnd(); ++it) {
        const Song& song = it.value();
        const std::optional<double> startFrame = sc::songStartFrame(
                song.mainCueFrame, song.firstSoundFrame, song.sampleRate);
        const sc::Plan plan = sc::plan(song.taken,
                song.hotcue1Frame,
                song.hotcue1IsStart,
                song.analysed ? startFrame : std::nullopt,
                sc::toleranceFrames(song.bpm, song.sampleRate));
        ++counts[plan.action];
        if ((plan.action == sc::Action::Add || plan.action == sc::Action::Shift) &&
                startFrame != song.mainCueFrame) {
            ++cueElsewhere;
        }
        if (plan.action == sc::Action::Shift) {
            shiftLines.append(song.name +
                    (plan.freeSlot == 1
                                    ? tr(": hotcue 1 -> 2")
                                    : tr(": hotcues 1-%1 -> 2-%2")
                                              .arg(plan.freeSlot)
                                              .arg(plan.freeSlot + 1)));
            todo.append(it.key());
        } else if (plan.action == sc::Action::Add) {
            todo.append(it.key());
        } else if (plan.action == sc::Action::Full) {
            fullLines.append(song.name + tr(": pads 1-8 full, left alone"));
        }
    }
    if (todo.isEmpty()) {
        QMessageBox::information(pParent,
                title,
                tr("Every analysed song already has hotcue 1 at its start (or pads 1-8 are "
                   "full: %1). Not analysed yet: %2.")
                        .arg(counts.value(sc::Action::Full))
                        .arg(counts.value(sc::Action::NoStart)));
        return;
    }
    shiftLines.sort(Qt::CaseInsensitive);
    fullLines.sort(Qt::CaseInsensitive);
    const QString intro =
            tr("Hotcue 1 becomes the start of the song (where Mixxx puts the cue point), as "
               "an unchecked start marker - it never sets the ONE.\n"
               "- hotcue 1 empty -> start marker added: %1 song(s)\n"
               "- hotcue 1 somewhere else -> hotcues move up one pad until the first free "
               "pad, start marker on 1: %2 song(s) (listed)\n"
               "- hotcue 1 already at the start: %3 song(s), unchanged\n"
               "- pads 1-8 all taken: %4 song(s), unchanged (listed)\n"
               "- not analysed yet: %5 song(s) - they get it when Mixxx analyses them.\n"
               "In %6 of these songs the cue point is more than 2 seconds away from the first "
               "sound: there the start marker goes to the first sound, the cue point stays.")
                    .arg(counts.value(sc::Action::Add))
                    .arg(counts.value(sc::Action::Shift))
                    .arg(counts.value(sc::Action::AlreadyThere))
                    .arg(counts.value(sc::Action::Full))
                    .arg(counts.value(sc::Action::NoStart))
                    .arg(cueElsewhere);
    if (!confirmPreview(pParent,
                title,
                intro,
                shiftLines + fullLines,
                tr("Set %n start marker(s)", "", static_cast<int>(todo.size())))) {
        return;
    }
    QProgressDialog progress(tr("Setting start markers..."),
            tr("Stop"),
            0,
            static_cast<int>(todo.size()),
            pParent);
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(0);
    int added = 0;
    int shifted = 0;
    int done = 0;
    for (const TrackId& trackId : std::as_const(todo)) {
        if (progress.wasCanceled()) {
            break;
        }
        if ((done++ % 25) == 0) {
            progress.setValue(done);
            QCoreApplication::processEvents();
        }
        // Through the Track object (decks see it at once, Mixxx saves the cues);
        // the plan is made again on the live track.
        const TrackPointer pTrack = m_pTrackCollectionManager->getTrackById(trackId);
        const sc::Result result = sc::applyAndKeepOne(pTrack);
        if (result.plan.action == sc::Action::Add) {
            ++added;
        } else if (result.plan.action == sc::Action::Shift) {
            ++shifted;
        }
    }
    progress.setValue(static_cast<int>(todo.size()));
    qInfo() << "Set start hotcues:" << added << "added," << shifted << "shifted of"
            << todo.size();
    QMessageBox::information(pParent,
            title,
            tr("Start markers set: %1 (%2 on an empty hotcue 1, %3 with the hotcues moved up).")
                    .arg(added + shifted)
                    .arg(added)
                    .arg(shifted));
}

void Library::slotMoveChorusMarkers() {
    // andy-custom IDEA-44 (Andy 2026-12-21): chorus markers go to pads 9+, pads
    // 2-8 stay free for loops. Counts first, then OK.
    namespace cs = mixxx::chorusslots;
    QWidget* pParent = QApplication::activeWindow();
    const QString title = tr("Move Chorus Markers to Pads 9+");
    struct Song {
        QString name;
        QSet<int> taken;
        QList<QPair<int, QString>> hotcues;
    };
    QHash<TrackId, Song> songs;
    QHash<TrackId, TrackId> partners; // stem <-> original: same pad on both files
    {
        const QSqlDatabase db = m_pTrackCollectionManager->internalCollection()->database();
        QSqlQuery query(db);
        if (!query.exec(QStringLiteral(
                    "SELECT id, artist, title FROM library WHERE mixxx_deleted = 0"))) {
            qWarning() << "Move chorus markers: library query failed" << query.lastError();
            return;
        }
        while (query.next()) {
            Song song;
            song.name = query.value(1).toString() + QStringLiteral(" - ") +
                    query.value(2).toString();
            songs.insert(TrackId(query.value(0)), song);
        }
        if (!query.exec(QStringLiteral(
                    "SELECT track_id, hotcue, type, label FROM cues WHERE hotcue >= 0"))) {
            qWarning() << "Move chorus markers: cues query failed" << query.lastError();
            return;
        }
        while (query.next()) {
            const auto it = songs.find(TrackId(query.value(0)));
            if (it == songs.end()) {
                continue;
            }
            const int hotcue = query.value(1).toInt();
            it->taken.insert(hotcue);
            if (query.value(2).toInt() == static_cast<int>(mixxx::CueType::HotCue)) {
                it->hotcues.append({hotcue, query.value(3).toString()});
            }
        }
        const auto pairs = mixxx::stempair::loadPairs(db);
        for (const auto& pair : pairs) {
            partners.insert(pair.stem.id, pair.original.id);
            partners.insert(pair.original.id, pair.stem.id);
        }
    }
    QStringList lines;
    QStringList stuckLines;
    QList<QPair<TrackId, QSet<int>>> todo;
    int markers = 0;
    QStringList moves;
    for (auto it = songs.constBegin(); it != songs.constEnd(); ++it) {
        const Song& song = it.value();
        const auto partner = songs.constFind(partners.value(it.key()));
        const QSet<int> alsoTaken = partner != songs.constEnd() ? partner->taken : QSet<int>();
        const cs::Plan plan = cs::plan(song.hotcues, song.taken, alsoTaken);
        if (plan.stuck > 0) {
            stuckLines.append(song.name + tr(": %n chorus marker(s) stay, no free pad from 9 up",
                                                  "",
                                                  plan.stuck));
        }
        if (plan.moves.isEmpty()) {
            continue;
        }
        moves.clear();
        for (const cs::Move& move : plan.moves) {
            moves.append(tr("%1 -> %2").arg(move.from + 1).arg(move.to + 1));
        }
        lines.append(song.name + QStringLiteral(": ") + moves.join(QStringLiteral(", ")));
        markers += static_cast<int>(plan.moves.size());
        todo.append({it.key(), alsoTaken});
    }
    if (todo.isEmpty()) {
        QMessageBox::information(pParent,
                title,
                tr("No chorus marker on pads 2-8 - nothing to move."));
        return;
    }
    lines.sort(Qt::CaseInsensitive);
    stuckLines.sort(Qt::CaseInsensitive);
    const QString intro =
            tr("%1 chorus marker(s) in %2 song(s) move from pads 2-8 to the first free pad from "
               "9 up (past 16 when 9-16 are full), so pads 2-8 stay free for loops. Same "
               "position, colour and name - the ONE and the bar grid don't change. Pad 1, "
               "plain hotcues, loops and other markers stay where they are. Each line: the "
               "song, old pad -> new pad.")
                    .arg(markers)
                    .arg(todo.size());
    if (!confirmPreview(pParent,
                title,
                intro,
                lines + stuckLines,
                tr("Move %n chorus marker(s)", "", markers))) {
        return;
    }
    QProgressDialog progress(tr("Moving chorus markers..."),
            tr("Stop"),
            0,
            static_cast<int>(todo.size()),
            pParent);
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(0);
    int moved = 0;
    int songsChanged = 0;
    int done = 0;
    for (const auto& [trackId, alsoTaken] : std::as_const(todo)) {
        if (progress.wasCanceled()) {
            break;
        }
        if ((done++ % 25) == 0) {
            progress.setValue(done);
            QCoreApplication::processEvents();
        }
        // Through the Track object (decks see it at once, Mixxx saves the cues);
        // the plan is made again on the live track.
        const TrackPointer pTrack = m_pTrackCollectionManager->getTrackById(trackId);
        if (!pTrack) {
            continue;
        }
        const cs::Plan result = cs::applyToTrack(*pTrack, alsoTaken);
        if (!result.moves.isEmpty()) {
            moved += static_cast<int>(result.moves.size());
            ++songsChanged;
        }
    }
    progress.setValue(static_cast<int>(todo.size()));
    qInfo() << "Move chorus markers:" << moved << "moved in" << songsChanged << "songs";
    QMessageBox::information(pParent,
            title,
            tr("%1 chorus marker(s) moved to pads 9+ in %2 song(s).")
                    .arg(moved)
                    .arg(songsChanged));
}

void Library::slotSyncStemPairs() {
    // Andy 2026-12-07: "I don't wanna have discrepancies between them".
    QWidget* pParent = QApplication::activeWindow();
    if (!m_pStemPairFollower) {
        return;
    }
    const QString title = tr("Sync Stems With Their Originals");
    const QSqlDatabase db = m_pTrackCollectionManager->internalCollection()->database();
    const QList<mixxx::stempair::Pair> pairs = mixxx::stempair::loadPairs(db);
    QList<mixxx::stempair::SyncStep> steps = mixxx::stempair::planSync(pairs);

    // andy-custom CP225: also the pairs with the same BPM whose beats sit at
    // different places. Only suspicious pairs without a stored offset get decoded.
    QStringList byHand;
    {
        QProgressDialog comparing(tr("Comparing the beats of stems and originals..."),
                tr("Skip"),
                0,
                0,
                pParent);
        comparing.setWindowModality(Qt::WindowModal);
        comparing.setMinimumDuration(0);
        const auto shifted = mixxx::stempair::findShiftedPairs(
                db, pairs, [&](const mixxx::stempair::Pair& pair) -> std::optional<double> {
                    comparing.show();
                    QCoreApplication::processEvents();
                    if (comparing.wasCanceled()) {
                        return std::nullopt;
                    }
                    return m_pStemPairFollower->measurePair(pair);
                });
        for (const auto& pair : shifted) {
            const auto gridApproved = [this](TrackId id) {
                const TrackPointer pTrack = m_pTrackCollectionManager->getTrackById(id);
                return pTrack && mixxx::bargrid::barsForTrack(*pTrack).approved;
            };
            const auto step = mixxx::stempair::planShift(pair,
                    gridApproved(pair.pair.stem.id),
                    gridApproved(pair.pair.original.id));
            if (step) {
                steps.append(*step);
            } else {
                byHand.append(mixxx::stempair::shiftLine(pair));
            }
        }
    }
    if (steps.isEmpty() && byHand.isEmpty()) {
        QMessageBox::information(pParent,
                title,
                tr("Every stem already has the same BPM, beats and key as its original."));
        return;
    }
    QStringList intro;
    QStringList lines;
    if (!steps.isEmpty()) {
        intro << tr("%n stem/original pair(s) differ. Each line: the song, the half that "
                    "changes, old -> new. The approved half wins (both approved: the newer "
                    "approval, neither: the original). Only BPM / beat grid / key change - "
                    "cues, loops and tags stay.",
                "",
                static_cast<int>(steps.size()));
        for (const auto& step : std::as_const(steps)) {
            lines.append(step.line);
        }
    }
    if (!byHand.isEmpty()) {
        intro << tr("%n pair(s) with the same BPM have their beats at different places. "
                    "Only you can tell which half is right, so nothing changes there: load "
                    "the right half and approve its grid (Ctrl+Shift+K = the playing deck, "
                    "Ctrl+Alt+K = the library selection), the other half gets its beats.",
                "",
                static_cast<int>(byHand.size()));
        if (!lines.isEmpty()) {
            lines << QString() << tr("Beats at different places, by hand:");
        }
        lines += byHand;
    }
    if (!confirmPreview(pParent,
                title,
                intro.join(QStringLiteral("\n\n")),
                lines,
                steps.isEmpty() ? QString()
                                : tr("Sync %n pair(s)", "", static_cast<int>(steps.size())))) {
        return;
    }

    // Lining a pair up decodes both files the first time (then it's cached), so
    // this takes a moment per pair.
    QProgressDialog progress(tr("Syncing stems with their originals..."),
            tr("Stop"),
            0,
            static_cast<int>(steps.size()),
            pParent);
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(0);
    int done = 0;
    for (const auto& step : std::as_const(steps)) {
        if (progress.wasCanceled()) {
            break;
        }
        progress.setValue(done);
        QCoreApplication::processEvents();
        const TrackPointer pWinner = m_pTrackCollectionManager->getTrackById(step.winner);
        if (pWinner) {
            // Approved winner -> both halves approved; otherwise only copied.
            const auto* pStore = mixxx::bpmapproval::Store::instance();
            const bool winnerApproved = pStore &&
                    pStore->isApproved(pWinner->getId(), pWinner->getBpm());
            m_pStemPairFollower->follow(pWinner,
                    step.grid,
                    step.key,
                    winnerApproved || step.gridApproved,
                    step.gridApproved,
                    pWinner->getBeats(),
                    false);
        }
        ++done;
    }
    progress.setValue(static_cast<int>(steps.size()));
    QMessageBox::information(pParent,
            title,
            tr("%1 of %2 pair(s) synced. A pair that couldn't be lined up is in the "
               "log (mixxx.log, StemPairFollower) - use Import From Original Track there.")
                    .arg(done)
                    .arg(steps.size()));
}

void Library::slotLinkStemHotcues() {
    // Andy B3 SPEC (2026-12-06) + N2 (2026-12-08): hotcues 1-16 are one set per song. First link:
    // the original wins, empty original slots get the stem's, real conflicts go
    // into a playlist of the stem files and every replaced stem cue into a report.
    QWidget* pParent = QApplication::activeWindow();
    if (!m_pStemPairFollower) {
        return;
    }
    const QSqlDatabase db = m_pTrackCollectionManager->internalCollection()->database();
    const QList<mixxx::stempair::HotcueLink> links = mixxx::stempair::planHotcueLinks(
            mixxx::stempair::loadPairs(db), mixxx::stempair::loadHotcueBanks(db));
    const QString title = tr("Share Hotcues Between Stems and Originals");
    if (links.isEmpty()) {
        QMessageBox::information(pParent,
                title,
                tr("Every stem already has the same hotcues 1-16 as its original."));
        return;
    }
    int conflicts = 0;
    QStringList lines;
    lines.reserve(links.size());
    for (const auto& link : links) {
        lines.append(link.line);
        conflicts += link.conflict ? 1 : 0;
    }
    if (!confirmPreview(pParent,
                title,
                tr("%n stem/original pair(s) get the same hotcues 1-16. The original wins; "
                   "slots empty on the original get the stem's cue. %1 pair(s) are "
                   "CONFLICTS (a checked stem cue gets replaced): their stems go into a "
                   "playlist to review, and every replaced stem cue is written to a report "
                   "file. Main cue, intro/outro and grids stay per file.",
                        "",
                        static_cast<int>(links.size()))
                        .arg(conflicts),
                lines,
                tr("Share %n pair(s)", "", static_cast<int>(links.size())))) {
        return;
    }

    // Write the report BEFORE anything changes: the stem cues stay recoverable.
    const QString reportPath = QDir(m_pConfig->getSettingsPath())
                                       .filePath(QStringLiteral("andy_hotcue_link_%1.txt")
                                                       .arg(QDateTime::currentDateTime()
                                                                       .toString(QStringLiteral(
                                                                               "yyMMdd-HHmmss"))));
    {
        QFile report(reportPath);
        if (!report.open(QIODevice::WriteOnly | QIODevice::Text) ||
                report.write(mixxx::stempair::hotcueLinkReport(links).toUtf8()) < 0) {
            QMessageBox::warning(pParent,
                    title,
                    tr("Could not write the report %1 - nothing was changed.").arg(reportPath));
            return;
        }
    }

    // Lining a pair up decodes both files the first time (then it's cached).
    QProgressDialog progress(tr("Sharing hotcues between stems and originals..."),
            tr("Stop"),
            0,
            static_cast<int>(links.size()),
            pParent);
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(0);
    int done = 0;
    int failed = 0;
    QList<TrackId> conflictStems;
    for (const auto& link : links) {
        if (progress.wasCanceled()) {
            break;
        }
        progress.setValue(done + failed);
        QCoreApplication::processEvents();
        if (m_pStemPairFollower->applyHotcueLink(link)) {
            ++done;
            if (link.conflict) {
                conflictStems.append(link.stem);
            }
        } else {
            ++failed;
        }
    }
    progress.setValue(static_cast<int>(links.size()));

    QString playlistName;
    if (!conflictStems.isEmpty()) {
        PlaylistDAO& playlistDao = m_pTrackCollectionManager->internalCollection()->getPlaylistDAO();
        playlistName = tr("Hotcue conflicts (stems) %1")
                               .arg(QDate::currentDate().toString(QStringLiteral("yyyy-MM-dd")));
        const int playlistId = playlistDao.createUniquePlaylist(&playlistName);
        if (playlistId == kInvalidPlaylistId ||
                !playlistDao.appendTracksToPlaylist(conflictStems, playlistId)) {
            playlistName.clear();
        }
    }
    QString message = tr("%1 of %2 pair(s) now share hotcues 1-16.").arg(done).arg(links.size());
    if (failed > 0) {
        message += QStringLiteral("\n") +
                tr("%1 pair(s) couldn't be lined up and were left alone (mixxx.log, "
                   "StemPairFollower).")
                        .arg(failed);
    }
    if (!playlistName.isEmpty()) {
        message += QStringLiteral("\n") +
                tr("Conflicts to review: playlist \"%1\" (%2 stem(s)).")
                        .arg(playlistName)
                        .arg(conflictStems.size());
    }
    message += QStringLiteral("\n") + tr("Replaced stem cues: %1").arg(reportPath);
    QMessageBox::information(pParent, title, message);
}

namespace {

/// CP193: the old stem's playlist entries become the kept stem, same position.
/// History (set log) playlists keep what was really played. Returns the
/// number of entries changed.
int swapPlaylistEntries(PlaylistDAO& playlistDao,
        const QSqlDatabase& db,
        TrackId retire,
        TrackId keep) {
    int changed = 0;
    QSet<int> playlistIds;
    playlistDao.getPlaylistsTrackIsIn(retire, &playlistIds);
    for (const int playlistId : std::as_const(playlistIds)) {
        if (playlistDao.getHiddenType(playlistId) == PlaylistDAO::PLHT_SET_LOG) {
            continue;
        }
        QList<int> positions;
        QSqlQuery query(db);
        query.prepare(QStringLiteral(
                "SELECT position FROM PlaylistTracks WHERE playlist_id = :playlist "
                "AND track_id = :track ORDER BY position DESC"));
        query.bindValue(":playlist", playlistId);
        query.bindValue(":track", retire.toVariant());
        if (!query.exec()) {
            continue;
        }
        while (query.next()) {
            positions.append(query.value(0).toInt());
        }
        bool keepIsIn = playlistDao.getTrackIds(playlistId).contains(keep);
        for (const int position : std::as_const(positions)) {
            if (!keepIsIn && playlistDao.insertTrackIntoPlaylist(keep, playlistId, position)) {
                keepIsIn = true;
                playlistDao.removeTrackFromPlaylist(playlistId, position + 1);
            } else {
                // Already there (or the insert failed): only drop the old entry.
                playlistDao.removeTrackFromPlaylist(playlistId, position);
            }
            ++changed;
        }
    }
    return changed;
}

} // namespace

void Library::slotRetireDuplicateStems() {
    // CP193 (Andy 2026-12-08): songs with an old stem AND a newer stem keep the
    // newer one; the old one is hidden and its file archived.
    QWidget* pParent = QApplication::activeWindow();
    if (!m_pStemPairFollower) {
        return;
    }
    TrackCollection* pCollection = m_pTrackCollectionManager->internalCollection();
    const QSqlDatabase db = pCollection->database();
    const QList<mixxx::stemretire::RetirePlan> plans = mixxx::stemretire::planRetirements(db);
    const QString title = tr("Retire Duplicate Stems");
    QList<mixxx::stemretire::RetirePlan> ready;
    QStringList lines;
    for (const auto& plan : plans) {
        lines.append(plan.line);
        if (plan.ready()) {
            ready.append(plan);
        }
    }
    if (ready.isEmpty()) {
        QMessageBox::information(pParent,
                title,
                plans.isEmpty()
                        ? tr("No song has more than one stem file.")
                        : tr("Every song with two stems has a conflict - see the log "
                             "(mixxx.log, StemRetire) or run this again after fixing them."));
        return;
    }
    const QStringList libraryDirs = pCollection->getRootDirStrings();
    if (!confirmPreview(pParent,
                title,
                tr("%n song(s) have an older stem next to a newer one. The NEWEST stem "
                   "stays. The old one's hotcues the original lacks go to the original and "
                   "the kept stem; its playlist and crate entries become the kept stem "
                   "(history stays); its plays and rating are added to the kept stem; then "
                   "it is HIDDEN (not removed) and its file MOVED into a \"retiredStems\" "
                   "folder next to its library folder - move that folder out yourself. "
                   "%1 song(s) marked SKIPPED have a conflict and stay as they are.",
                        "",
                        static_cast<int>(ready.size()))
                        .arg(plans.size() - ready.size()),
                lines,
                tr("Retire %n stem(s)", "", static_cast<int>(ready.size())))) {
        return;
    }

    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyMMdd-HHmmss"));
    const QString reportPath = QDir(m_pConfig->getSettingsPath())
                                       .filePath(QStringLiteral("andy_retired_stems_%1.txt")
                                                       .arg(stamp));
    QFile report(reportPath);
    if (!report.open(QIODevice::WriteOnly | QIODevice::Text)) {
        QMessageBox::warning(pParent,
                title,
                tr("Could not write the report %1 - nothing was changed.").arg(reportPath));
        return;
    }
    const auto write = [&report](const QString& text) {
        report.write((text + QLatin1Char('\n')).toUtf8());
        report.flush();
    };
    write(QStringLiteral("Retire duplicate stems (CP193), %1").arg(stamp));
    write(QStringLiteral("Undo per song: move the file back from the archive path, then "
                         "Library -> Hidden Tracks -> Unhide."));
    for (const auto& plan : plans) {
        if (!plan.ready()) {
            write(plan.line);
        }
    }
    write(QString());

    PlaylistDAO& playlistDao = pCollection->getPlaylistDAO();
    QProgressDialog progress(
            tr("Retiring duplicate stems..."), tr("Stop"), 0, static_cast<int>(ready.size()), pParent);
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(0);
    int retired = 0;
    int moved = 0;
    int entries = 0;
    int failed = 0;
    QSet<QString> archiveFolders;
    for (int i = 0; i < ready.size(); ++i) {
        if (progress.wasCanceled()) {
            break;
        }
        progress.setValue(i);
        QCoreApplication::processEvents();
        const auto& plan = ready[i];
        write(plan.label);
        write(QStringLiteral("  kept:    %1").arg(plan.keepLocation));
        write(QStringLiteral("  retired: %1").arg(plan.retireLocation));
        TrackPointer pOld = m_pTrackCollectionManager->getTrackById(plan.retire);
        TrackPointer pKeep = m_pTrackCollectionManager->getTrackById(plan.keep);
        if (!pOld || !pKeep) {
            write(QStringLiteral("  FAILED: could not load the tracks - nothing changed"));
            ++failed;
            continue;
        }
        if (PlayerInfo::instance().isTrackLoaded(pOld)) {
            write(QStringLiteral("  SKIPPED: the old stem is loaded in a deck - nothing changed"));
            ++failed;
            continue;
        }
        // 1. Cues: old stem -> original, then original -> kept stem (lined up
        //    by audio like every other stem copy).
        if (!plan.toOriginal.isEmpty()) {
            mixxx::stempair::HotcueLink toOriginal;
            toOriginal.stem = plan.retire;
            toOriginal.original = plan.original;
            toOriginal.toOriginal = plan.toOriginal;
            if (!m_pStemPairFollower->applyHotcueLink(toOriginal)) {
                write(QStringLiteral("  FAILED: old stem couldn't be lined up with the "
                                     "original - nothing changed"));
                ++failed;
                continue;
            }
            mixxx::stempair::HotcueLink toKeep;
            toKeep.stem = plan.keep;
            toKeep.original = plan.original;
            toKeep.toStem = plan.toOriginal;
            QStringList slotNumbers;
            for (int slot : plan.toOriginal) {
                slotNumbers << QString::number(slot + 1);
            }
            write(QStringLiteral("  hotcues %1 -> original").arg(slotNumbers.join(QStringLiteral(", "))));
            if (m_pStemPairFollower->applyHotcueLink(toKeep)) {
                write(QStringLiteral("  hotcues %1 -> kept stem").arg(slotNumbers.join(QStringLiteral(", "))));
            } else {
                write(QStringLiteral("  NOTE: kept stem couldn't be lined up - run Share "
                                     "Hotcues Between Stems and Originals for it"));
            }
        }
        // 2. Playlists and crates (BEFORE hiding: Mixxx's hide drops the track
        //    from every playlist).
        const int swapped = swapPlaylistEntries(playlistDao, db, plan.retire, plan.keep);
        entries += swapped;
        const QSet<CrateId> keepCrates = pCollection->crates().collectCrateIdsOfTracks({plan.keep});
        int crateCount = 0;
        const auto retireCrates = pCollection->crates().collectCrateIdsOfTracks({plan.retire});
        for (const CrateId& crateId : retireCrates) {
            if (!keepCrates.contains(crateId)) {
                pCollection->addCrateTracks(crateId, {plan.keep});
            }
            pCollection->removeCrateTracks(crateId, {plan.retire});
            ++crateCount;
        }
        entries += crateCount;
        write(QStringLiteral("  playlist entries swapped: %1, crates: %2").arg(swapped).arg(crateCount));
        // 3. Plays and rating.
        const PlayCounter oldPlays = pOld->getPlayCounter();
        if (oldPlays.getTimesPlayed() > 0 || oldPlays.isPlayed()) {
            PlayCounter plays = pKeep->getPlayCounter();
            plays.setTimesPlayed(plays.getTimesPlayed() + oldPlays.getTimesPlayed());
            if (oldPlays.getLastPlayedAt() > plays.getLastPlayedAt()) {
                plays.setLastPlayedAt(oldPlays.getLastPlayedAt());
            }
            plays.setPlayedFlag(plays.isPlayed() || oldPlays.isPlayed());
            pKeep->setPlayCounter(plays);
            write(QStringLiteral("  plays +%1").arg(oldPlays.getTimesPlayed()));
        }
        if (pKeep->getRating() <= 0 && pOld->getRating() > 0) {
            pKeep->setRating(pOld->getRating());
            write(QStringLiteral("  rating %1").arg(pOld->getRating()));
        }
        if (m_pCrowdRatings) {
            const int ratings = m_pCrowdRatings->moveAll(plan.retire, plan.keep);
            if (ratings != 0) {
                write(ratings > 0
                                ? QStringLiteral("  crowd ratings +%1").arg(ratings)
                                : QStringLiteral("  NOTE: crowd ratings could not be moved"));
            }
        }
        const QString oldLocation = pOld->getLocation();
        pOld.reset();
        pKeep.reset();
        // 4. Hide (never purge).
        if (!m_pTrackCollectionManager->hideTracks({plan.retire})) {
            write(QStringLiteral("  FAILED to hide - file left in place"));
            ++failed;
            continue;
        }
        ++retired;
        // 5. Archive the file.
        QString error;
        QString target = mixxx::stemretire::archivePathFor(oldLocation, libraryDirs, &error);
        if (target.isEmpty()) {
            write(QStringLiteral("  hidden; file NOT moved: %1").arg(error));
            continue;
        }
        const QFileInfo targetInfo(target);
        QDir().mkpath(targetInfo.path());
        for (int n = 2; QFileInfo::exists(target); ++n) {
            target = targetInfo.path() + QLatin1Char('/') + targetInfo.completeBaseName() +
                    QStringLiteral(" (%1).").arg(n) + targetInfo.suffix();
        }
        if (QFile::rename(oldLocation, target)) {
            ++moved;
            archiveFolders.insert(QDir::toNativeSeparators(
                    target.left(target.indexOf(QStringLiteral("/retiredStems/")) +
                            QStringLiteral("/retiredStems").size())));
            write(QStringLiteral("  hidden; file -> %1").arg(target));
        } else {
            write(QStringLiteral("  hidden; file NOT moved (in use?) - move it by hand: %1")
                            .arg(oldLocation));
        }
    }
    progress.setValue(static_cast<int>(ready.size()));
    report.close();

    QString message = tr("%1 of %2 old stem(s) hidden, %3 file(s) moved, %4 playlist/crate "
                         "entries now point at the kept stem.")
                              .arg(retired)
                              .arg(ready.size())
                              .arg(moved)
                              .arg(entries);
    if (!archiveFolders.isEmpty()) {
        message += QStringLiteral("\n") +
                tr("Archive: %1").arg(QStringList(archiveFolders.cbegin(), archiveFolders.cend()).join(QStringLiteral(", ")));
    }
    if (failed > 0) {
        message += QStringLiteral("\n") + tr("%1 song(s) left alone - see the report.").arg(failed);
    }
    if (plans.size() > ready.size()) {
        message += QStringLiteral("\n") +
                tr("%1 song(s) skipped because of a conflict - listed in the report.")
                        .arg(plans.size() - ready.size());
    }
    message += QStringLiteral("\n") + tr("Report: %1").arg(reportPath);
    QMessageBox::information(pParent, title, message);
}

void Library::slotTagSelectedTracks() {
    QWidget* pView = nullptr;
    const TrackPointerList tracks = selectedTracksForShortcut(&pView);
    if (!pView) {
        return;
    }
    tagTracks(tracks, pView);
}

bool Library::tagTracks(const TrackPointerList& tracks, QWidget* pParent) {
    if (tracks.isEmpty()) {
        return false;
    }
    namespace te = mixxx::trackedits;
    const QString settingsPath = m_pConfig->getSettingsPath();
    QStringList comments;
    for (const auto& pTrack : tracks) {
        comments.append(pTrack->getComment());
    }
    const QString subject = tracks.size() == 1
            ? tracks.first()->getInfo()
            : tr("%n songs", "", static_cast<int>(tracks.size()));
    const auto edit = te::DlgTagTracks::ask(
            pParent, subject, comments, te::loadTagList(settingsPath));
    if (!edit) {
        return false;
    }
    // Outbox first (it is what reaches the box), then the Mixxx rows (so the tags
    // show and are searchable right away). Never the file: only the box writes MP3s.
    const QDateTime now = QDateTime::currentDateTime();
    const QString date = now.toString(QStringLiteral("yyMMdd"));
    const QString libraryRoot = boxsync::configuredLibraryRoot(settingsPath);
    QList<QJsonObject> entries;
    const QSqlDatabase db = m_pTrackCollectionManager->internalCollection()->database();
    for (const auto& pTrack : tracks) {
        // CP237: the box knows a stem on the external drive by its place on the laptop.
        const QString location = mixxx::drivestems::laptopPathOf(db, pTrack->getLocation());
        entries.append(te::makeOutboxEntry(*edit,
                location,
                boxsync::relpathOf(libraryRoot, location),
                pTrack->getArtist(),
                pTrack->getTitle(),
                pTrack->getComment(),
                pTrack->getGrouping(),
                now));
    }
    if (!te::appendToOutbox(settingsPath, entries)) {
        QMessageBox::warning(pParent,
                tr("Tag"),
                tr("Could not write %1 - nothing was changed.")
                        .arg(QDir::toNativeSeparators(te::outboxFilePath(settingsPath))));
        return false;
    }
    for (const auto& pTrack : tracks) {
        const QString comment = te::applyToComment(pTrack->getComment(), *edit, date);
        const QString grouping = te::applyToGrouping(pTrack->getGrouping(), edit->energy);
        if (comment != pTrack->getComment() || grouping != pTrack->getGrouping()) {
            pTrack->setComment(comment);
            pTrack->setGrouping(grouping);
            m_pTrackCollectionManager->saveTrack(pTrack);
        }
    }
    slotRefreshUnsynced();
    return true;
}

int Library::approveBpm(const TrackPointerList& tracks, bool approve, QWidget* pParent) {
    QHash<TrackId, double> bpms;
    TrackPointerList withBpm;
    for (const auto& pTrack : tracks) {
        const double bpm = pTrack ? pTrack->getBpm() : 0;
        if (pTrack && pTrack->getId().isValid() && bpm > 0) {
            bpms.insert(pTrack->getId(), bpm);
            withBpm.append(pTrack);
        }
    }
    if (bpms.isEmpty() || !m_pBpmApproval) {
        return 0;
    }
    const QString settingsPath = m_pConfig->getSettingsPath();
    if (approve) {
        // Outbox first: approving = "this is MY BPM" → high (box bpm + MP3, rounded).
        const QDateTime now = QDateTime::currentDateTime();
        const QString libraryRoot = boxsync::configuredLibraryRoot(settingsPath);
        QList<QJsonObject> entries;
        const QSqlDatabase db = m_pTrackCollectionManager->internalCollection()->database();
        for (const auto& pTrack : std::as_const(withBpm)) {
            const QString location =
                    mixxx::drivestems::laptopPathOf(db, pTrack->getLocation()); // CP237
            const QString relpath = boxsync::relpathOf(libraryRoot, location);
            if (relpath.isEmpty()) {
                continue; // outside library_root: the box can't know it
            }
            entries.append(boxsync::makeApprovedBpmEntry(location,
                    relpath,
                    pTrack->getBpm(),
                    pTrack->getArtist(),
                    pTrack->getTitle(),
                    now));
        }
        if (!entries.isEmpty() &&
                !mixxx::trackedits::appendToOutbox(settingsPath, entries)) {
            QMessageBox::warning(pParent,
                    tr("Approve BPM"),
                    tr("Could not write %1 - nothing was changed.")
                            .arg(QDir::toNativeSeparators(
                                    mixxx::trackedits::outboxFilePath(settingsPath))));
            return 0;
        }
    }
    if (!m_pBpmApproval->setApproved(bpms, approve)) {
        QMessageBox::warning(pParent,
                approve ? tr("Approve BPM") : tr("Remove BPM approval"),
                tr("Could not save the BPM approval in the library database."));
        return 0;
    }
    if (approve) {
        slotRefreshUnsynced();
        // IDEA-36: the other half of a stem/original pair gets it too.
        // approveGrid() does that itself, with the grid approval.
        if (!m_approvingGrid && m_pStemPairFollower) {
            m_pStemPairFollower->followApproval(withBpm, false);
        }
    }
    return static_cast<int>(bpms.size());
}

int Library::approveGrid(const TrackPointerList& tracks, bool approve, QWidget* pParent) {
    TrackPointerList withBeats;
    for (const auto& pTrack : tracks) {
        if (pTrack && pTrack->getId().isValid() && pTrack->getBeats()) {
            withBeats.append(pTrack);
        }
    }
    if (withBeats.isEmpty() || !m_pBarGrid) {
        return 0;
    }
    if (approve) {
        // A correct grid implies a correct BPM (Andy).
        // approveBpm() shows its own warning when the outbox / DB fails.
        m_approvingGrid = true;
        const int approved = approveBpm(withBeats, true, pParent);
        m_approvingGrid = false;
        if (approved == 0) {
            return 0;
        }
    }
    int changed = 0;
    for (const auto& pTrack : std::as_const(withBeats)) {
        if (mixxx::bargrid::setGridApproved(pTrack, approve)) {
            ++changed;
        }
    }
    if (approve && m_pStemPairFollower) {
        m_pStemPairFollower->followApproval(withBeats, true); // IDEA-36
    }
    return changed;
}

void Library::slotRefreshUnsynced() {
    if (m_pUnsyncedFeature) {
        m_pUnsyncedFeature->refresh();
    }
    emit unsyncedEditsChanged();
}

void Library::slotCreateCrate() {
    m_pCrateFeature->slotCreateCrate();
}

void Library::onSkinLoadFinished() {
    // Enable the default selection when a new skin is loaded.
    m_pSidebarModel->activateDefaultSelection();
}

bool Library::requestAddDir(const QString& dir) {
    // We only call this method if the user has picked a new directory via a
    // file dialog. This means the system sandboxer (if we are sandboxed) has
    // granted us permission to this folder. Create a security bookmark while we
    // have permission so that we can access the folder on future runs. We need
    // to canonicalize the path so we first wrap the directory string with a
    // QDir.
    QDir directory(dir);
    Sandbox::createSecurityTokenForDir(directory);

    DirectoryDAO::AddResult result =
            m_pTrackCollectionManager->addDirectory(mixxx::FileInfo(dir));
    QString error;
    switch (result) {
    case DirectoryDAO::AddResult::Ok:
        break;
    case DirectoryDAO::AddResult::AlreadyWatching:
        error = tr("This or a parent directory is already in your library.");
        break;
    case DirectoryDAO::AddResult::InvalidOrMissingDirectory:
        error = tr(
                "This or a listed directory does not exist or is inaccessible.\n"
                "Aborting the operation to avoid library inconsistencies");
        break;
    case DirectoryDAO::AddResult::UnreadableDirectory:
        error = tr(
                "This directory can not be read.");
        break;
    case DirectoryDAO::AddResult::SqlError:
        error = tr(
                "An unknown error occurred.\n"
                "Aborting the operation to avoid library inconsistencies");
        break;
    default:
        return false;
    }
    if (!error.isEmpty()) {
        QMessageBox::information(nullptr,
                tr("Can't add Directory to Library"),
                tr("Could not add <b>%1</b> to your library.\n\n%2")
                        .arg(directory.absolutePath(), error));
        return false;
    }

    return true;
}

bool Library::requestRemoveDir(const QString& dir, LibraryRemovalType removalType) {
    // Remove the directory from the directory list.
    DirectoryDAO::RemoveResult result =
            m_pTrackCollectionManager->removeDirectory(mixxx::FileInfo(dir));
    if (result != DirectoryDAO::RemoveResult::Ok) {
        switch (result) {
        case DirectoryDAO::RemoveResult::NotFound:
        case DirectoryDAO::RemoveResult::SqlError:
            QMessageBox::information(nullptr,
                    tr("Can't remove Directory from Library"),
                    tr("An unknown error occurred."));
            break;
        default:
            DEBUG_ASSERT(!"unreachable");
        }
        return false;
    }

    switch (removalType) {
    case LibraryRemovalType::KeepTracks:
        break;
    case LibraryRemovalType::HideTracks:
        // Mark all tracks in this directory as deleted but DON'T purge them
        // in case the user re-adds them manually.
        m_pTrackCollectionManager->hideAllTracks(dir);
        break;
    case LibraryRemovalType::PurgeTracks:
        // The user requested that we purge all metadata.
        m_pTrackCollectionManager->purgeAllTracks(dir);
        break;
    default:
        DEBUG_ASSERT(!"unreachable");
    }

    return true;
}

bool Library::requestRelocateDir(const QString& oldDir, const QString& newDir) {
    DirectoryDAO::RelocateResult result =
            m_pTrackCollectionManager->relocateDirectory(oldDir, newDir);
    if (result == DirectoryDAO::RelocateResult::Ok) {
        return true;
    }

    QString error;
    switch (result) {
    case DirectoryDAO::RelocateResult::InvalidOrMissingDirectory:
        error = tr(
                "This directory does not exist or is inaccessible.");
        break;
    case DirectoryDAO::RelocateResult::UnreadableDirectory:
        error = tr(
                "This directory can not be read.");
        break;
    default:
        DEBUG_ASSERT(!"unreachable");
    }
    if (!error.isEmpty()) {
        QMessageBox::information(nullptr,
                tr("Relink Directory"),
                tr("Could not relink <b>%1</b> to <b>%2</b>.\n\n%3")
                        .arg(oldDir, newDir, error));
    }
    return false;
}

void Library::setFont(const QFont& font) {
    QFontMetrics currMetrics(m_trackTableFont);
    QFontMetrics newMetrics(font);
    double currFontHeight = currMetrics.height();
    double newFontHeight = newMetrics.height();

    m_trackTableFont = font;
    emit setTrackTableFont(font);

    // adapt the previous font height/row height ratio
    int scaledRowHeight = static_cast<int>(std::round(
            (newFontHeight / currFontHeight) * m_iTrackTableRowHeight));
    setRowHeight(scaledRowHeight);
}

void Library::setRowHeight(int rowHeight) {
    m_iTrackTableRowHeight = rowHeight;
    emit setTrackTableRowHeight(rowHeight);
}

void Library::setEditMetadataSelectedClick(bool enabled) {
    m_editMetadataSelectedClick = enabled;
    emit setSelectedClick(enabled);
}

void Library::loadCounterpartAligned(TrackPointer pTrack,
        const QString& targetGroup,
        const QString& sourceGroup,
        double signedOffsetSeconds) {
    emit loadCounterpartAlignedToPlayer(
            std::move(pTrack), targetGroup, sourceGroup, signedOffsetSeconds);
}

TrackId Library::similaritySeedFor(const Track& track) {
    SimilarityIndex* pIndex = similarityIndex();
    VERIFY_OR_DEBUG_ASSERT(pIndex) {
        return TrackId();
    }
    const TrackId ownId = track.getId();
    const auto hasVector = [pIndex](TrackId id) {
        return pIndex->hasVectorFor(id);
    };
    // Cheap path first: the DB lookup for the original only runs for a stem
    // without a vector of its own.
    if (ownId.isValid() && hasVector(ownId)) {
        return ownId;
    }
    const bool isStem = mixxx::stemoriginal::isStemFileLocation(track.getLocation());
    TrackId originalId;
    if (isStem && m_pTrackCollectionManager) {
        originalId = mixxx::stemoriginal::findOriginalTrackId(
                m_pTrackCollectionManager->internalCollection()->database(), track);
    }
    return SimilarityIndex::chooseSeed(ownId, isStem, originalId, hasVector);
}

void Library::showSimilarTracks(TrackId seedTrackId) {
    VERIFY_OR_DEBUG_ASSERT(m_pSimilarFeature) {
        return;
    }
    m_pSimilarFeature->showSimilarTo(seedTrackId);
}

void Library::searchTracksInCollection(const QString& query) {
    VERIFY_OR_DEBUG_ASSERT(m_pMixxxLibraryFeature) {
        return;
    }
    m_pMixxxLibraryFeature->searchAndActivate(query);
    emit switchToView(m_sTrackViewName);
    m_pSidebarModel->activateDefaultSelection();
}

#ifdef __ENGINEPRIME__
std::unique_ptr<mixxx::LibraryExporter> Library::makeLibraryExporter(
        QWidget* parent) {
    return std::make_unique<mixxx::LibraryExporter>(
            parent, m_pConfig, m_pTrackCollectionManager);
}
#endif

bool Library::isTrackIdInCurrentLibraryView(const TrackId& trackId) {
    VERIFY_OR_DEBUG_ASSERT(trackId.isValid()) {
        return false;
    }
    if (m_pLibraryWidget) {
        return m_pLibraryWidget->isTrackInCurrentView(trackId);
    } else {
        return false;
    }
}

void Library::slotSaveCurrentViewState() const {
    if (m_pLibraryWidget) {
        return m_pLibraryWidget->saveCurrentViewState();
    }
}

void Library::slotRestoreCurrentViewState() const {
    if (m_pLibraryWidget) {
        return m_pLibraryWidget->restoreCurrentViewState();
    }
}

LibraryTableModel* Library::trackTableModel() const {
    VERIFY_OR_DEBUG_ASSERT(m_pMixxxLibraryFeature) {
        return nullptr;
    }

    return m_pMixxxLibraryFeature->trackTableModel();
}
