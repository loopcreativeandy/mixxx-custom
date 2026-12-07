#include "library/library.h"

#include <QApplication>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QJsonObject>
#include <QLabel>
#include <QMessageBox>
#include <QPlainTextEdit>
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
#include "library/stemoriginal.h"
#include "library/trackset/similar/similarfeature.h"
#include "library/lyrics/lyricsindex.h"
#include "library/trackset/lyrics/lyricsfeature.h"
#include "library/trackset/unsynced/unsyncedfeature.h"
#include "library/boxsync/boxsync.h"
#include "library/bargrid/bargridstore.h"
#include "library/bpmapproval/bpmapproval.h"
#include "library/stempairfollower.h"
#include "library/trackedits/dlgtagtracks.h"
#include "library/trackedits/trackeditlog.h"
#include "library/traktor/traktorfeature.h"
#include "mixer/playermanager.h"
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

    connect(m_pTrackCollectionManager,
            &TrackCollectionManager::libraryScanFinished,
            this,
            &Library::slotRefreshLibraryModels);

    // andy-custom CP162 (IDEA-27): approved-BPM table + cache (own table, created here).
    m_pBpmApproval = new mixxx::bpmapproval::Store(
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

void Library::slotSyncStemPairs() {
    // Andy 2026-12-07: "I don't wanna have discrepancies between them".
    QWidget* pParent = QApplication::activeWindow();
    if (!m_pStemPairFollower) {
        return;
    }
    const QList<mixxx::stempair::SyncStep> steps = mixxx::stempair::planSync(
            mixxx::stempair::loadPairs(
                    m_pTrackCollectionManager->internalCollection()->database()));
    const QString title = tr("Sync Stems With Their Originals");
    if (steps.isEmpty()) {
        QMessageBox::information(pParent,
                title,
                tr("Every stem already has the same BPM and key as its original."));
        return;
    }
    QStringList lines;
    lines.reserve(steps.size());
    for (const auto& step : steps) {
        lines.append(step.line);
    }
    QDialog dialog(pParent);
    dialog.setWindowTitle(title);
    auto* pLayout = new QVBoxLayout(&dialog);
    auto* pLabel = new QLabel(
            tr("%n stem/original pair(s) differ. Each line: the song, the half that "
               "changes, old -> new. The approved half wins (both approved: the newer "
               "approval, neither: the original). Only BPM / beat grid / key change - "
               "cues, loops and tags stay.",
                    "",
                    static_cast<int>(steps.size())),
            &dialog);
    pLabel->setWordWrap(true);
    pLayout->addWidget(pLabel);
    auto* pList = new QPlainTextEdit(lines.join(QChar('\n')), &dialog);
    pList->setReadOnly(true);
    pList->setLineWrapMode(QPlainTextEdit::NoWrap);
    pList->setMinimumSize(760, 420);
    pLayout->addWidget(pList);
    auto* pButtons = new QDialogButtonBox(QDialogButtonBox::Cancel, &dialog);
    pButtons->addButton(tr("Sync %n pair(s)", "", static_cast<int>(steps.size())),
            QDialogButtonBox::AcceptRole);
    connect(pButtons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(pButtons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    pLayout->addWidget(pButtons);
    if (dialog.exec() != QDialog::Accepted) {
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
    for (const auto& step : steps) {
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
                    winnerApproved,
                    false,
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
    for (const auto& pTrack : tracks) {
        entries.append(te::makeOutboxEntry(*edit,
                pTrack->getLocation(),
                boxsync::relpathOf(libraryRoot, pTrack->getLocation()),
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
        for (const auto& pTrack : std::as_const(withBpm)) {
            const QString relpath = boxsync::relpathOf(libraryRoot, pTrack->getLocation());
            if (relpath.isEmpty()) {
                continue; // outside library_root: the box can't know it
            }
            entries.append(boxsync::makeApprovedBpmEntry(pTrack->getLocation(),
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
        // A correct grid implies a correct BPM (Andy 2026-12-05 10:28).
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
