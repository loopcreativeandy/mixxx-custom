#pragma once

#include <QFont>
#include <QList>
#include <QObject>
#include <QPointer>
#include <memory>
#include <optional>

#include "analyzer/trackanalysisscheduler.h"
#include "library/library_decl.h"
#ifdef __ENGINEPRIME__
#include "library/trackset/crate/crateid.h"
#endif
#include "preferences/usersettings.h"
#include "track/track_decl.h"
#include "track/trackid.h"
#include "util/db/dbconnectionpool.h"
#include "util/parented_ptr.h"

class AnalysisFeature;
class BrowseFeature;
class ControlObject;
class ControlPushButton;
class CrateFeature;
class ExternalDrive;
class LibraryControl;
class LibraryFeature;
class LibraryTableModel;
class KeyboardEventFilter;
class MixxxLibraryFeature;
class PlayerManager;
class PlaylistFeature;
class AutoDJFeature;
class RecordingManager;
class SidebarModel;
class SmartPlaylistFeature;
class SimilarFeature;
class LyricsFeature;
class LyricsIndex;
class UnsyncedFeature;
namespace mixxx::bpmapproval {
class Store;
}
namespace mixxx::crowdrating {
class Store;
} // namespace mixxx::crowdrating
namespace mixxx::bargrid {
class Store;
} // namespace mixxx::bargrid
namespace mixxx::stempair {
class Follower;
}
class SimilarityIndex;
class TrackCollectionManager;
class WSearchLineEdit;
class WLibrarySidebar;
class WLibrary;
class QAbstractItemModel;

#ifdef __ENGINEPRIME__
namespace mixxx {
class LibraryExporter;
} // namespace mixxx
#endif

// A Library class is a container for all the model-side aspects of the library.
// A library widget can be attached to the Library object by calling bindLibraryWidget.
class Library: public QObject {
    Q_OBJECT

  public:
    Library(QObject* parent,
            UserSettingsPointer pConfig,
            mixxx::DbConnectionPoolPtr pDbConnectionPool,
            TrackCollectionManager* pTrackCollectionManager,
            PlayerManager* pPlayerManager,
            RecordingManager* pRecordingManager);
    ~Library() override;

    void stopPendingTasks();

    /// andy-custom CP234: the external drive switch and where the drive is.
    ExternalDrive* externalDrive() const {
        return m_pExternalDrive;
    }

    const mixxx::DbConnectionPoolPtr& dbConnectionPool() const {
        return m_pDbConnectionPool;
    }

    TrackCollectionManager* trackCollectionManager() const;

    AutoDJFeature* autoDJFeature() const {
        return m_pAutoDJFeature;
    }

    TrackAnalysisScheduler::Pointer createTrackAnalysisScheduler(
            int numWorkerThreads,
            AnalyzerModeFlags modeFlags) const;

    void bindSearchboxWidget(WSearchLineEdit* pSearchboxWidget);
    void bindSidebarWidget(WLibrarySidebar* sidebarWidget);
    void bindLibraryWidget(WLibrary* libraryWidget,
                    KeyboardEventFilter* pKeyboard);

    void addFeature(LibraryFeature* feature);

    /// Needed for exposing models to QML
    LibraryTableModel* trackTableModel() const;

    bool isTrackIdInCurrentLibraryView(const TrackId& trackId);

    int getTrackTableRowHeight() const {
        return m_iTrackTableRowHeight;
    }

    const QFont& getTrackTableFont() const {
        return m_trackTableFont;
    }

    bool selectedClickEnabled() const {
        return m_editMetadataSelectedClick;
    }

    //static Library* buildDefaultLibrary();

    static const int kDefaultRowHeightPx;

    void setFont(const QFont& font);
    void setRowHeight(int rowHeight);
    void setEditMetadataSelectedClick(bool enable);

    /// Triggers a new search in the internal track collection
    /// and shows the results by switching the view.
    void searchTracksInCollection(const QString& query);

    /// andy-custom: shows the tracks most similar to `seedTrackId` in the "Similar"
    /// sidebar item and switches to it.
    /// The track whose similarity vector is used for `track`: itself, or for a
    /// stem file without a vector, its original. Invalid if there is none.
    TrackId similaritySeedFor(const Track& track);
    void showSimilarTracks(TrackId seedTrackId);
    /// andy-custom (CP97): load `pTrack` into `targetGroup` as an aligned clone
    /// of `sourceGroup` - see BaseTrackPlayerImpl::loadCounterpartAligned().
    void loadCounterpartAligned(TrackPointer pTrack,
            const QString& targetGroup,
            const QString& sourceGroup,
            double signedOffsetSeconds);

    /// andy-custom: the similarity index, for callers that need to know whether a track
    /// can be used as a seed before offering the action. Never null.
    SimilarityIndex* similarityIndex() const {
        return m_pSimilarityIndex.get();
    }

    bool requestAddDir(const QString& directory);
    bool requestRemoveDir(const QString& directory, LibraryRemovalType removalType);
    bool requestRelocateDir(const QString& previousDirectory, const QString& newDirectory);

#ifdef __ENGINEPRIME__
    std::unique_ptr<mixxx::LibraryExporter> makeLibraryExporter(QWidget* parent);
#endif

    /// Andy's side pane: ask the pane (if the skin has one) to show a playlist.
    /// andy-custom CP152: the tag box for `tracks`; on Save the edit goes into the
    /// outbox (for the box) and into the Mixxx rows. True if something was saved.
    bool tagTracks(const TrackPointerList& tracks, QWidget* pParent);
    /// andy-custom CP162 (IDEA-27): track menu BPM → Approve BPM / Remove BPM approval.
    /// Approve stores Mixxx's current BPM as approved and queues a HIGH outbox entry
    /// (next Ctrl+B → box bpm + MP3); remove only greys it (nothing for the box).
    /// Tracks without a BPM are skipped. Returns the number of tracks changed.
    int approveBpm(const TrackPointerList& tracks, bool approve, QWidget* pParent);
    /// andy-custom IDEA-29 step 4: "Approve grid" (track menu, Ctrl+Shift+K) = BPM +
    /// beat grid + its ONEs in one level: approveBpm() (outbox + andy_bpm_approved)
    /// first, then the bar-grid row approved with the current fingerprint. Remove =
    /// grid approval only (the BPM approval stays - Andy: BPM right ≠ grid right).
    /// Tracks without beats are skipped. Returns the number of grids changed.
    int approveGrid(const TrackPointerList& tracks, bool approve, QWidget* pParent);
    /// andy-custom CP176: the selected tracks of the focused track table (main library or
    /// side pane), else of the library's current one - so keyboard shortcuts (Ctrl+T,
    /// Ctrl+Shift+K fallback, Ctrl+Alt+K) also work while the search box has focus.
    /// *ppView (optional) = that table, nullptr when there is none.
    TrackPointerList selectedTracksForShortcut(QWidget** ppView = nullptr) const;

    void requestOpenPlaylistInSidePane(int playlistId) {
        emit openPlaylistInSidePane(playlistId);
    }

  public slots:
    void slotShowTrackModel(QAbstractItemModel* model);
    void slotSwitchToView(const QString& view);
    /// Show the Tracks view (Ctrl+Shift+F in the search box)
    void slotSwitchToTracks();
    void slotLoadTrack(TrackPointer pTrack);
#ifdef __STEM__
    void slotLoadTrackToPlayer(TrackPointer pTrack,
            const QString& group,
            mixxx::StemChannelSelection stemMask,
            bool play);
#else
    void slotLoadTrackToPlayer(TrackPointer pTrack, const QString& group, bool play);
#endif
    void slotLoadLocationToPlayer(const QString& location, const QString& group, bool play);
    void slotRefreshLibraryModels();
    void slotCreatePlaylist();
    void slotCreateCrate();
    /// andy-custom CP152 (Ctrl+T): the tag box for the selected songs of the focused
    /// track table.
    void slotTagSelectedTracks();
    /// andy-custom IDEA-36: one-off "stem and original agree" sync, preview first.
    void slotSyncStemPairs();
    void slotLinkStemHotcues(); // andy-custom B3
    void slotRetireDuplicateStems(); // andy-custom CP193
    void slotConvertCueColours(); // andy-custom A4
    void slotSetStartHotcues(); // andy-custom IDEA-43
    void slotMoveChorusMarkers(); // andy-custom IDEA-44
    /// andy-custom CP152: re-read the outbox ("Unsynced (N)"), e.g. after a box push.
    void slotRefreshUnsynced();
    void onSkinLoadFinished();
    void slotSaveCurrentViewState() const;
    void slotRestoreCurrentViewState() const;

  signals:
    /// andy-custom CP153: the outbox changed (tagged in Mixxx / pushed) - Box menu count.
    void unsyncedEditsChanged();
    /// andy-custom CP170 (D1): the Lyrics view became (in)active.
    void lyricsViewActiveChanged(bool active);
    /// Andy's side pane: emitted via requestOpenPlaylistInSidePane().
    void openPlaylistInSidePane(int playlistId);
    void showTrackModel(QAbstractItemModel* model, bool restoreState = true);
    void switchToView(const QString& view);
    void loadTrack(TrackPointer pTrack);
    void loadCounterpartAlignedToPlayer(TrackPointer pTrack,
            const QString& targetGroup,
            const QString& sourceGroup,
            double signedOffsetSeconds);
#ifdef __STEM__
    void loadTrackToPlayer(TrackPointer pTrack,
            const QString& group,
            mixxx::StemChannelSelection stemMask,
            bool play = false);
#else
    void loadTrackToPlayer(TrackPointer pTrack,
            const QString& group,
            bool play = false);
#endif
    void restoreSearch(const QString&);
    void search(const QString& text);
    void disableSearch();
    /// andy-custom: re-run the current search (stem search mode changed)
    void refreshSearch();
    void pasteFromSidebar();
    // emit this signal to enable/disable the cover art widget
    void enableCoverArtDisplay(bool);
    void selectTrack(const TrackId&);
    void trackSelected(TrackPointer pTrack);
    void analyzeTracks(const QList<AnalyzerScheduledTrack>& tracks);
#ifdef __ENGINEPRIME__
    void exportLibrary();
    void exportCrate(CrateId crateId);
    void exportPlaylist(int playlistId);
#endif
    void saveModelState();
    void restoreModelState();

    void setTrackTableFont(const QFont& font);
    void setTrackTableRowHeight(int rowHeight);
    void setSelectedClick(bool enable);

    void onTrackAnalyzerProgress(TrackId trackId, AnalyzerProgress analyzerProgress);

  private slots:
      void onPlayerManagerTrackAnalyzerProgress(TrackId trackId, AnalyzerProgress analyzerProgress);
      void onPlayerManagerTrackAnalyzerIdle();

  private:
    const UserSettingsPointer m_pConfig;

    // The Mixxx database connection pool
    const mixxx::DbConnectionPoolPtr m_pDbConnectionPool;

    const QPointer<TrackCollectionManager> m_pTrackCollectionManager;

    parented_ptr<SidebarModel> m_pSidebarModel;
    parented_ptr<LibraryControl> m_pLibraryControl;

    QList<LibraryFeature*> m_features;
    const static QString m_sTrackViewName;
    const static QString m_sAutoDJViewName;
    WLibrary* m_pLibraryWidget;
    MixxxLibraryFeature* m_pMixxxLibraryFeature;
    PlaylistFeature* m_pPlaylistFeature;
    AutoDJFeature* m_pAutoDJFeature;
    CrateFeature* m_pCrateFeature;
    SmartPlaylistFeature* m_pSmartPlaylistFeature;
    SimilarFeature* m_pSimilarFeature;
    std::unique_ptr<SimilarityIndex> m_pSimilarityIndex;
    LyricsFeature* m_pLyricsFeature; // andy-custom CP148
    UnsyncedFeature* m_pUnsyncedFeature = nullptr; // andy-custom CP152
    mixxx::bpmapproval::Store* m_pBpmApproval = nullptr; // andy-custom CP162, child QObject
    mixxx::crowdrating::Store* m_pCrowdRatings = nullptr; // andy-custom CP205, child QObject
    mixxx::bargrid::Store* m_pBarGrid = nullptr; // andy-custom IDEA-29, child QObject
    mixxx::stempair::Follower* m_pStemPairFollower = nullptr; // andy-custom IDEA-36, child
    bool m_approvingGrid = false; // IDEA-36: approveGrid() follows itself
    std::unique_ptr<LyricsIndex> m_pLyricsIndex;
    AnalysisFeature* m_pAnalysisFeature;
    BrowseFeature* m_pBrowseFeature;
    QFont m_trackTableFont;
    int m_iTrackTableRowHeight;
    bool m_editMetadataSelectedClick;
    QScopedPointer<ControlObject> m_pKeyNotation;
    // andy-custom: [Library],stem_search_mode (0 all, 1 stems only, 2 no stems)
    std::unique_ptr<ControlPushButton> m_pStemSearchMode;
    // andy-custom CP170 (D3): [Library],history_practice_mode as a control, so the skin
    // settings can switch it next to Zouk / Fusion. Mirrors the config key that
    // SetlogFeature reads (written on every change).
    std::unique_ptr<ControlPushButton> m_pPracticeMode;
    ExternalDrive* m_pExternalDrive = nullptr; // andy-custom CP234, child QObject
    // CP235: what the scanner has been told, nothing before the first look.
    std::optional<QString> m_driveMusicPath;
    bool m_isDriveLayoutUnknown = false;
    void slotExternalDriveChanged();
    void slotDriveStemsUpdated(const DriveStemsSummary& summary);
    // andy-custom CP170 (D1): the Lyrics view is showing -> search bar shows its ♪ button.
    bool m_lyricsViewActive = false;
    void setLyricsViewActive(bool active);
};
