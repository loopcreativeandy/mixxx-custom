#include "widget/wtrackmenu.h"

#include <QApplication>
#include <QCheckBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFutureWatcher>
#include <QHash>
#include <QInputDialog>
#include <QJsonObject>
#include <QList>
#include <QListWidget>
#include <QMessageBox>
#include <QModelIndex>
#include <QPushButton>
#include <QSqlDatabase>
#include <QVBoxLayout>
#include <QtConcurrentRun>

#include "analyzer/analyzerscheduledtrack.h"
#include "analyzer/analyzersilence.h"
#include "analyzer/analyzertrack.h"
#include "control/controlobject.h"
#include "library/crowdrating/crowdratingsession.h"
#include "library/coverartutils.h"
#include "library/dao/trackschema.h"
#include "library/dlgtagfetcher.h"
#include "library/dlgtrackinfo.h"
#include "library/dlgtrackinfomulti.h"
#include "library/dlgtrackmetadataexport.h"
#include "library/externaltrackcollection.h"
#include "library/library.h"
#include "library/playlisttablemodel.h"
#include "library/relatedtracks.h"
#include "library/settracklist.h"
#include "library/similarity/similarityindex.h"
#include "library/stemaudioalign.h"
#include "library/stemoriginal.h"
#include "library/stemswap.h"
#include "library/trackcollection.h"
#include "library/trackcollectionmanager.h"
#include "library/trackmodel.h"
#include "library/trackmodeliterator.h"
#include "library/trackprocessing.h"
#include "library/trackset/crate/crate.h"
#include "library/trackset/crate/cratefeaturehelper.h"
#include "library/trackset/crate/cratesummary.h"
#include "mixer/playerinfo.h"
#include "mixer/playermanager.h"
#include "library/bargrid/bargridstore.h"
#include "moc_wtrackmenu.cpp"
#include "preferences/colorpalettesettings.h"
#include "preferences/configobject.h"
#include "preferences/dialog/dlgprefdeck.h"
#include "sources/soundsourceproxy.h"
#include "track/track.h"
#include "util/defs.h"
#include "util/desktophelper.h"
#include "util/parented_ptr.h"
#include "util/qt.h"
#include "util/widgethelper.h"
#include "widget/findonwebmenufactory.h"
#include "widget/wcolorpickeraction.h"
#include "widget/wcoverartlabel.h"
#include "widget/wcoverartmenu.h"
#include "widget/wfindonwebmenu.h"
#include "widget/wmenucheckbox.h"
#include "widget/wsearchrelatedtracksmenu.h"
// WStarRating is required for DlgTrackInfo
#include "widget/wstarrating.h"
#include "widget/wstarratingaction.h"
#ifdef __STEM__
#include "widget/wtrackstemmenu.h"
#endif

constexpr WTrackMenu::Features WTrackMenu::kDeckTrackMenuFeatures;

namespace {
const QString kAppGroup = QStringLiteral("[App]");

// Stem swap state, GUI thread only.
// One swap at a time: a second click while the first is still measuring is
// ignored rather than racing it for the same free deck.
bool s_stemSwapInFlight = false;
// Measured codec delay per stem track, seconds (original -> stem). A pair's
// delay never changes, so swapping back and forth measures only once.
QHash<TrackId, double> s_stemSwapOffsetCache;

const QString samplerTrString(int i) {
    return QObject::tr("Sampler %1").arg(i);
}

const char* kOrigTrTextProperty = "origTrText";

/// How many playlists the "Add to Playlist" submenu shows before it offers
/// "Show All Playlists" instead (Andy, 2026-09-23: the unlimited list covered
/// his entire screen).
constexpr int kPlaylistMenuPageSize = 20;
const char* kBpmScaleProperty = "bpmScale";

void appendBpmPreviewtoBpmAction(QAction* pAction, const double bpm) {
    QString text = pAction->property(kOrigTrTextProperty).toString();
    bool ok = false;
    const double scale = pAction->property(kBpmScaleProperty).toDouble(&ok);
    if (ok && !text.isEmpty()) {
        QString scaledBpm = QString::number(bpm * scale, 'f', 2);
        // This is claimed to be the most performant way to get
        // * 2 decimals for floating point values and
        // * no trailing zero or dot for even numbers
        // https://stackoverflow.com/a/65789182
        while (scaledBpm.back() == '0') {
            scaledBpm.chop(1);
        }
        if (scaledBpm.back() == '.') {
            scaledBpm.chop(1);
        }
        text.append(QStringLiteral(" | %1 BPM").arg(scaledBpm));
        pAction->setText(text);
    }
}

void storeActionTextAndScaleInProperties(QAction* pAction, const double scale) {
    VERIFY_OR_DEBUG_ASSERT(pAction && scale != 0.0) {
        return;
    }
    pAction->setProperty(kOrigTrTextProperty, QVariant::fromValue(pAction->text()));
    pAction->setProperty(kBpmScaleProperty, QVariant(scale));
}

} // namespace

bool WTrackMenu::s_showPurgeSuccessPopup = true;
bool WTrackMenu::s_confirmForAutoDjReplace = true;

WTrackMenu::WTrackMenu(
        QWidget* parent,
        UserSettingsPointer pConfig,
        Library* pLibrary,
        Features flags,
        TrackModel* trackModel)
        : QMenu(parent),
          m_pTrackModel(trackModel),
          m_pConfig(pConfig),
          m_pLibrary(pLibrary),
          m_pNumSamplers(kAppGroup, QStringLiteral("num_samplers")),
          m_pNumDecks(kAppGroup, QStringLiteral("num_decks")),
          m_pNumPreviewDecks(kAppGroup, QStringLiteral("num_preview_decks")),
          m_bSearchRelatedMenuLoaded(false),
          m_bFindOnWebMenuLoaded(false),
          m_bPlaylistMenuLoaded(false),
          m_bPlaylistMenuShowAll(false),
          m_bCrateMenuLoaded(false),
          m_eActiveFeatures(flags),
          m_eTrackModelFeatures(Feature::TrackModelFeatures) {
    // Warn if any of the chosen features depend on a TrackModel
    VERIFY_OR_DEBUG_ASSERT(trackModel || (m_eTrackModelFeatures & flags) == 0) {
        // Remove unsupported features
        m_eActiveFeatures &= !m_eTrackModelFeatures;
    }

    createMenus();
    createActions();
    setupActions();
}

WTrackMenu::~WTrackMenu() {
    // ~QPointer() needs the definition of the wrapped type
    // upon deletion! Otherwise the behavior is undefined.
    // The wrapped types of some QPointer members are only
    // forward declared in the header file.
}

int WTrackMenu::getTrackCount() const {
    if (m_pTrackModel) {
        return m_trackIndexList.size();
    } else {
        return m_pTrack ? 1 : 0;
    }
}

const QString WTrackMenu::getDeckGroup() const {
    return m_deckGroup;
}

void WTrackMenu::closeEvent(QCloseEvent* event) {
    // Unfortunately, trackMenuVisible(false) is emitted before the menu is effectively
    // closed, which causes issues in WTrackProperty::slotShowTrackMenuChangeRequest.
    // Explicitly hide() to avoid this.
    hide();
    // Actually the event is accepted by default. doing it explicitly doesn't hurt.
    // If it's not accepted the menu remains open and entire GUI will be blocked!
    event->accept();
    emit trackMenuVisible(false);
}

void WTrackMenu::popup(const QPoint& pos, QAction* at) {
    if (isEmpty()) {
        return;
    }
    QMenu::popup(pos, at);
    emit trackMenuVisible(true);
}

void WTrackMenu::createMenus() {
    {
        // andy-custom: rate how a track worked on the floor in the live session
        m_pCrowdRatingMenu = make_parented<QMenu>(this);
        m_pCrowdRatingMenu->setTitle(tr("Crowd Rating"));
        const struct {
            QString text;
            CrowdRatingSession::Kind kind;
        } entries[] = {
                {tr("Worked excellently (++)"), CrowdRatingSession::Kind::PlusPlus},
                {tr("Worked well"), CrowdRatingSession::Kind::Plus},
                {tr("Neutral"), CrowdRatingSession::Kind::Neutral},
                {tr("Didn't work"), CrowdRatingSession::Kind::Minus},
                {tr("Didn't work at all (--)"), CrowdRatingSession::Kind::MinusMinus},
        };
        for (const auto& entry : entries) {
            auto* pAction = m_pCrowdRatingMenu->addAction(entry.text);
            const int kind = static_cast<int>(entry.kind);
            connect(pAction, &QAction::triggered, this, [this, kind]() {
                slotCrowdRate(kind);
            });
        }
    }

    if (featureIsEnabled(Feature::LoadTo)) {
        m_pLoadToMenu = make_parented<QMenu>(this);
        m_pLoadToMenu->setTitle(tr("Load to"));
        m_pDeckMenu = make_parented<QMenu>(m_pLoadToMenu);
        m_pDeckMenu->setTitle(tr("Deck"));
        m_pSamplerMenu = make_parented<QMenu>(m_pLoadToMenu);
        m_pSamplerMenu->setTitle(tr("Sampler"));
    }

    if (featureIsEnabled(Feature::Playlist)) {
        m_pPlaylistMenu = make_parented<QMenu>(this);
        m_pPlaylistMenu->setTitle(tr("Add to Playlist"));
        connect(m_pPlaylistMenu, &QMenu::aboutToShow, this, &WTrackMenu::slotPopulatePlaylistMenu);
    }

    if (featureIsEnabled(Feature::Crate)) {
        m_pCrateMenu = make_parented<QMenu>(this);
        m_pCrateMenu->setTitle(tr("Crates"));
        m_pCrateMenu->setObjectName("CratesMenu");
        connect(m_pCrateMenu, &QMenu::aboutToShow, this, &WTrackMenu::slotPopulateCrateMenu);
    }

    if (featureIsEnabled(Feature::Metadata)) {
        m_pMetadataMenu = make_parented<QMenu>(this);
        m_pMetadataMenu->setTitle(tr("Metadata"));

        m_pMetadataUpdateExternalCollectionsMenu = make_parented<QMenu>(m_pMetadataMenu);
        m_pMetadataUpdateExternalCollectionsMenu->setTitle(tr("Update external collections"));

        m_pCoverMenu = make_parented<WCoverArtMenu>(m_pMetadataMenu);
        m_pCoverMenu->setTitle(tr("Cover Art"));
        connect(m_pCoverMenu.get(),
                &WCoverArtMenu::coverInfoSelected,
                this,
                &WTrackMenu::slotCoverInfoSelected);
        connect(m_pCoverMenu.get(),
                &WCoverArtMenu::reloadCoverArt,
                this,
                &WTrackMenu::slotReloadCoverArt);
    }

    if (featureIsEnabled(Feature::BPM)) {
        m_pBPMMenu = make_parented<QMenu>(this);
        m_pBPMMenu->setTitle(tr("Adjust BPM"));
    }

    if (featureIsEnabled(Feature::Color)) {
        m_pColorMenu = make_parented<QMenu>(this);
        m_pColorMenu->setTitle(tr("Select Color"));
    }

    m_pHotcueMenu = make_parented<QMenu>(this);
    m_pHotcueMenu->setTitle(tr("Hotcues"));

    if (featureIsEnabled(Feature::Reset)) {
        m_pClearMetadataMenu = make_parented<QMenu>(this);
        //: Reset metadata in right click track context menu in library
        m_pClearMetadataMenu->setTitle(tr("Clear"));
    }

    if (featureIsEnabled(Feature::Analyze)) {
        m_pAnalyzeMenu = make_parented<QMenu>(this);
        m_pAnalyzeMenu->setTitle(tr("Analyze"));
    }

    if (featureIsEnabled(Feature::SearchRelated)) {
        DEBUG_ASSERT(!m_pSearchRelatedMenu);
        m_pSearchRelatedMenu =
                make_parented<WSearchRelatedTracksMenu>(this);
        connect(m_pSearchRelatedMenu,
                &QMenu::aboutToShow,
                this,
                [this] {
                    if (m_bSearchRelatedMenuLoaded) {
                        return;
                    }
                    m_pSearchRelatedMenu->clear();
                    const auto pTrack = getFirstTrackPointer();
                    if (pTrack) {
                        // Ensure it's enabled, else we can't add actions.
                        VERIFY_OR_DEBUG_ASSERT(m_pSearchRelatedMenu->isEnabled()) {
                            m_pSearchRelatedMenu->setEnabled(true);
                        }
                        m_pSearchRelatedMenu->addActionsForTrack(*pTrack);
                    }
                    m_pSearchRelatedMenu->setEnabled(
                            !m_pSearchRelatedMenu->isEmpty());
                    m_bSearchRelatedMenuLoaded = true;
                });
        connect(m_pSearchRelatedMenu,
                &WSearchRelatedTracksMenu::triggerSearch,
                this,
                [this](const QString& searchQuery) {
                    m_pLibrary->searchTracksInCollection(searchQuery);
                    hide();
                });
    }

    if (featureIsEnabled(Feature::FindOnWeb)) {
        DEBUG_ASSERT(!m_pFindOnWebMenu);
        m_pFindOnWebMenu = make_parented<WFindOnWebMenu>(this);
        connect(m_pFindOnWebMenu,
                &QMenu::aboutToShow,
                this,
                [this] {
                    if (m_bFindOnWebMenuLoaded) {
                        return;
                    }
                    m_pFindOnWebMenu->clear();
                    const auto pTrack = getFirstTrackPointer();
                    if (pTrack) {
                        mixxx::library::createFindOnWebSubmenus(
                                m_pFindOnWebMenu,
                                *pTrack);
                    }
                    m_pFindOnWebMenu->setEnabled(
                            !m_pFindOnWebMenu->isEmpty());
                    m_bFindOnWebMenuLoaded = true;
                });
    }

    if (featureIsEnabled(Feature::RemoveFromDisk)) {
        // Qt added QFile::MoveToTrash() in 5.15. If that's not available we
        // permanently delete files, put the action into a submenu for safety
        // reasons and display different messages in the delete dialogs.
#if QT_VERSION < QT_VERSION_CHECK(5, 15, 0)
        m_pRemoveFromDiskMenu = make_parented<QMenu>(this);
        m_pRemoveFromDiskMenu->setTitle(tr("Delete Track Files"));
#endif
    }
}

void WTrackMenu::createActions() {
    const auto hideRemoveKeySequence =
            // TODO(XXX): Qt6 replace enum | with QKeyCombination
            QKeySequence(static_cast<int>(kHideRemoveShortcutModifier) |
                    kHideRemoveShortcutKey);

    if (featureIsEnabled(Feature::AutoDJ)) {
        m_pAutoDJBottomAct = make_parented<QAction>(tr("Add to Auto DJ Queue (bottom)"), this);
        connect(m_pAutoDJBottomAct, &QAction::triggered, this, &WTrackMenu::slotAddToAutoDJBottom);

        m_pAutoDJTopAct = make_parented<QAction>(tr("Add to Auto DJ Queue (top)"), this);
        connect(m_pAutoDJTopAct, &QAction::triggered, this, &WTrackMenu::slotAddToAutoDJTop);

        m_pAutoDJReplaceAct = make_parented<QAction>(tr("Add to Auto DJ Queue (replace)"), this);
        connect(m_pAutoDJReplaceAct, &QAction::triggered, this, &WTrackMenu::slotAddToAutoDJReplace);
    }

    if (featureIsEnabled(Feature::Remove)) {
        // Keyboard shortcuts are set here just to have them displayed in the menu.
        // Actual keypress is handled in WTrackTableView::keyPressEvent().
        m_pRemoveAct = make_parented<QAction>(tr("Remove"), this);
        m_pRemoveAct->setShortcut(hideRemoveKeySequence);
        connect(m_pRemoveAct, &QAction::triggered, this, &WTrackMenu::slotRemove);

        m_pRemovePlaylistAct = make_parented<QAction>(tr("Remove from Playlist"), this);
        m_pRemovePlaylistAct->setShortcut(hideRemoveKeySequence);
        connect(m_pRemovePlaylistAct, &QAction::triggered, this, &WTrackMenu::slotRemove);

        // andy-custom: per-entry version of the playlist sidebar's "Replace
        // Tracks With Stem Versions / Stem Tracks With Originals" (CP46).
        // The label follows the selection, see updateMenus().
        m_pReplaceWithCounterpartAct =
                make_parented<QAction>(tr("Replace with Stem Version"), this);
        connect(m_pReplaceWithCounterpartAct,
                &QAction::triggered,
                this,
                &WTrackMenu::slotReplaceWithCounterpart);

        m_pRemoveCrateAct = make_parented<QAction>(tr("Remove from Crate"), this);
        m_pRemoveCrateAct->setShortcut(hideRemoveKeySequence);
        connect(m_pRemoveCrateAct, &QAction::triggered, this, &WTrackMenu::slotRemove);
    }

    if (featureIsEnabled(Feature::HideUnhidePurge)) {
        m_pHideAct = make_parented<QAction>(tr("Hide from Library"), this);
        // This is just for having the shortcut displayed next to the action in the menu.
        // The actual keypress is handled in WTrackTableView::keyPressEvent().
        // Note: don't show the hotkey for more than one action
        if (!featureIsEnabled(Feature::Remove)) {
            m_pHideAct->setShortcut(hideRemoveKeySequence);
        }
        connect(m_pHideAct, &QAction::triggered, this, &WTrackMenu::slotHide);

        m_pUnhideAct = make_parented<QAction>(tr("Unhide from Library"), this);
        connect(m_pUnhideAct, &QAction::triggered, this, &WTrackMenu::slotUnhide);

        m_pPurgeAct = make_parented<QAction>(tr("Purge from Library"), this);
        connect(m_pPurgeAct, &QAction::triggered, this, &WTrackMenu::slotPurge);
    }

    if (featureIsEnabled(Feature::RemoveFromDisk)) {
#if QT_VERSION >= QT_VERSION_CHECK(5, 15, 0)
        m_pRemoveFromDiskAct = make_parented<QAction>(tr("Move Track File(s) to Trash"), this);
#else
        m_pRemoveFromDiskAct = make_parented<QAction>(
                tr("Delete Files from Disk"), m_pRemoveFromDiskMenu);
#endif
        connect(m_pRemoveFromDiskAct,
                &QAction::triggered,
                this,
                &WTrackMenu::slotRemoveFromDisk);
    }

    if (featureIsEnabled(Feature::Metadata)) {
        m_pStarRatingAction = make_parented<WStarRatingAction>(this);
        m_pStarRatingAction->setObjectName("RatingAction");
        connect(m_pStarRatingAction,
                &WStarRatingAction::ratingSet,
                this,
                &WTrackMenu::slotSetRating);
    }

    if (featureIsEnabled(Feature::Properties)) {
        m_pPropertiesAct = make_parented<QAction>(tr("Properties"), this);
        // This is just for having the shortcut displayed next to the action
        // when the menu is invoked from the tracks table.
        // The keypress is caught in WTrackTableView::keyPressEvent
        if (m_pTrackModel) {
            m_pPropertiesAct->setShortcut(
                    // TODO(XXX): Qt6 replace enum | with QKeyCombination
                    QKeySequence(
                            static_cast<int>(kPropertiesShortcutModifier) |
                            kPropertiesShortcutKey));
        }
        connect(m_pPropertiesAct, &QAction::triggered, this, &WTrackMenu::slotShowDlgTrackInfo);
    }

    if (featureIsEnabled(Feature::FileBrowser)) {
        m_pFileBrowserAct = make_parented<QAction>(tr("Open in File Browser"), this);
        connect(m_pFileBrowserAct, &QAction::triggered, this, &WTrackMenu::slotOpenInFileBrowser);
    }

    if (featureIsEnabled(Feature::SelectInLibrary)) {
        m_pSelectInLibraryAct = make_parented<QAction>(tr("Select in Library"), this);
        connect(m_pSelectInLibraryAct, &QAction::triggered, this, &WTrackMenu::slotSelectInLibrary);
    }

    if (featureIsEnabled(Feature::FindSimilar)) {
        m_pFindSimilarAct = make_parented<QAction>(tr("Find Similar"), this);
        connect(m_pFindSimilarAct, &QAction::triggered, this, &WTrackMenu::slotFindSimilar);
    }

    if (featureIsEnabled(Feature::SwapWithStem)) {
        m_pSwapWithStemAct = make_parented<QAction>(tr("Swap with Stem Track"), this);
        m_pSwapWithStemAct->setToolTip(
                tr("Load the stem/original counterpart of this track at the same "
                   "position, aligned to the measured audio offset. A playing "
                   "deck is not touched - the counterpart goes into another deck, "
                   "fade over by hand. A stopped deck gets it in place."));
        connect(m_pSwapWithStemAct, &QAction::triggered, this, &WTrackMenu::slotSwapWithStem);
    }

    if (featureIsEnabled(Feature::Metadata)) {
        m_pImportMetadataFromFileAct =
                make_parented<QAction>(tr("Import From File Tags"), m_pMetadataMenu);
        connect(m_pImportMetadataFromFileAct,
                &QAction::triggered,
                this,
                &WTrackMenu::slotImportMetadataFromFileTags);

        m_pImportFromOriginalTrackAct =
                make_parented<QAction>(tr("Import From Original Track"), m_pMetadataMenu);
        m_pImportFromOriginalTrackAct->setToolTip(
                tr("Copy hot cues, loops, beat grid, BPM, key, tags and cover "
                   "art from the non-stem track this stem file was made from"));
        connect(m_pImportFromOriginalTrackAct,
                &QAction::triggered,
                this,
                &WTrackMenu::slotImportFromOriginalTrack);

        m_pCopyCoverFromOriginalTrackAct = make_parented<QAction>(
                tr("Copy Cover From Original Track"), m_pMetadataMenu);
        m_pCopyCoverFromOriginalTrackAct->setToolTip(
                tr("Show the cover art of the non-stem track this stem file was "
                   "made from. Only the cover changes, in Mixxx only - nothing "
                   "is written into the files"));
        connect(m_pCopyCoverFromOriginalTrackAct,
                &QAction::triggered,
                this,
                &WTrackMenu::slotCopyCoverFromOriginalTrack);

        m_pImportMetadataFromMusicBrainzAct =
                make_parented<QAction>(tr("Import From MusicBrainz"), m_pMetadataMenu);
        connect(m_pImportMetadataFromMusicBrainzAct,
                &QAction::triggered,
                this,
                &WTrackMenu::slotShowDlgTagFetcher);

        m_pExportMetadataAct =
                make_parented<QAction>(tr("Export To File Tags"), m_pMetadataMenu);
        connect(m_pExportMetadataAct,
                &QAction::triggered,
                this,
                &WTrackMenu::slotExportMetadataIntoFileTags);

        // andy-custom CP152: the Ctrl+T tag box (replaces the CP119 "Rate / Tag
        // for the Files" dialog, Andy 2026-12-03).
        m_pRateOrTagForFilesAct = make_parented<QAction>(tr("Tag..."), m_pMetadataMenu);
        m_pRateOrTagForFilesAct->setShortcut(QKeySequence(tr("Ctrl+T")));
        m_pRateOrTagForFilesAct->setToolTip(
                tr("Add / remove tags, rate, set the energy; sent to the box with "
                   "the next box sync"));
        connect(m_pRateOrTagForFilesAct,
                &QAction::triggered,
                this,
                &WTrackMenu::slotRateOrTagForFiles);

        m_pMarkPlayedAction = make_parented<QAction>(tr("Mark as Played"), this);
        connect(m_pMarkPlayedAction,
                &QAction::triggered,
                this,
                &WTrackMenu::slotMarkAsPlayed);

        m_pMarkUnplayedAction = make_parented<QAction>(tr("Mark as Unplayed"), this);
        connect(m_pMarkUnplayedAction,
                &QAction::triggered,
                this,
                &WTrackMenu::slotMarkAsUnplayed);

        m_updateInExternalTrackCollections.reserve(
                m_pLibrary->trackCollectionManager()->externalCollections().size());
        for (auto* const pExternalTrackCollection :
                m_pLibrary->trackCollectionManager()->externalCollections()) {
            UpdateExternalTrackCollection updateInExternalTrackCollection;
            updateInExternalTrackCollection.pExternalTrackCollection = pExternalTrackCollection;
            updateInExternalTrackCollection.pAction = make_parented<QAction>(
                    pExternalTrackCollection->name(), m_pMetadataMenu);
            updateInExternalTrackCollection.pAction->setToolTip(
                    pExternalTrackCollection->description());
            m_updateInExternalTrackCollections += updateInExternalTrackCollection;
            connect(updateInExternalTrackCollection.pAction,
                    &QAction::triggered,
                    this,
                    [this, pExternalTrackCollection] {
                        slotUpdateExternalTrackCollection(pExternalTrackCollection);
                    });
        }
    }

    if (featureIsEnabled(Feature::Reset)) {
        // Clear metadata actions
        m_pClearBeatsAction = make_parented<QAction>(tr("BPM and Beatgrid"), m_pClearMetadataMenu);
        connect(m_pClearBeatsAction, &QAction::triggered, this, &WTrackMenu::slotClearBeats);

        m_pClearPlayCountAction = make_parented<QAction>(tr("Play Count"), m_pClearMetadataMenu);
        connect(m_pClearPlayCountAction, &QAction::triggered, this, &WTrackMenu::slotClearPlayCount);

        m_pClearRatingAction = make_parented<QAction>(tr("Rating"), m_pClearMetadataMenu);
        connect(m_pClearRatingAction, &QAction::triggered, this, &WTrackMenu::slotClearRating);

        m_pClearMainCueAction = make_parented<QAction>(tr("Cue Point"), m_pClearMetadataMenu);
        connect(m_pClearMainCueAction, &QAction::triggered, this, &WTrackMenu::slotResetMainCue);

        m_pClearHotCuesAction = make_parented<QAction>(tr("Hotcues"), m_pClearMetadataMenu);
        connect(m_pClearHotCuesAction, &QAction::triggered, this, &WTrackMenu::slotClearHotCues);

        m_pClearIntroCueAction = make_parented<QAction>(tr("Intro"), m_pClearMetadataMenu);
        connect(m_pClearIntroCueAction, &QAction::triggered, this, &WTrackMenu::slotResetIntroCue);

        m_pClearOutroCueAction = make_parented<QAction>(tr("Outro"), m_pClearMetadataMenu);
        connect(m_pClearOutroCueAction, &QAction::triggered, this, &WTrackMenu::slotResetOutroCue);

        m_pClearLoopsAction = make_parented<QAction>(tr("Loops"), m_pClearMetadataMenu);
        connect(m_pClearLoopsAction, &QAction::triggered, this, &WTrackMenu::slotClearLoops);

        m_pClearKeyAction = make_parented<QAction>(tr("Key"), m_pClearMetadataMenu);
        connect(m_pClearKeyAction, &QAction::triggered, this, &WTrackMenu::slotClearKey);

        m_pClearReplayGainAction = make_parented<QAction>(tr("ReplayGain"), m_pClearMetadataMenu);
        connect(m_pClearReplayGainAction, &QAction::triggered, this, &WTrackMenu::slotClearReplayGain);

        m_pClearWaveformAction = make_parented<QAction>(tr("Waveform"), m_pClearMetadataMenu);
        connect(m_pClearWaveformAction, &QAction::triggered, this, &WTrackMenu::slotClearWaveform);

        m_pClearCommentAction = make_parented<QAction>(tr("Comment"), m_pClearMetadataMenu);
        connect(m_pClearCommentAction, &QAction::triggered, this, &WTrackMenu::slotClearComment);

        m_pClearAllMetadataAction = make_parented<QAction>(tr("All"), m_pClearMetadataMenu);
        connect(m_pClearAllMetadataAction, &QAction::triggered, this, &WTrackMenu::slotClearAllMetadata);

        m_pSortHotcuesByPositionCompressAction = make_parented<QAction>(
                tr("Sort hotcues by position (remove offsets)"), m_pHotcueMenu);
        connect(m_pSortHotcuesByPositionCompressAction,
                &QAction::triggered,
                this,
                [this]() {
                    slotSortHotcuesByPosition(HotcueSortMode::RemoveOffsets);
                });
        m_pSortHotcuesByPositionAction = make_parented<QAction>(
                tr("Sort hotcues by position"), m_pHotcueMenu);
        connect(m_pSortHotcuesByPositionAction,
                &QAction::triggered,
                this,
                [this]() {
                    slotSortHotcuesByPosition(HotcueSortMode::KeepOffsets);
                });
    }

    if (featureIsEnabled(Feature::BPM)) {
        m_pBpmLockAction = make_parented<QAction>(tr("Lock BPM"), m_pBPMMenu);
        m_pBpmUnlockAction = make_parented<QAction>(tr("Unlock BPM"), m_pBPMMenu);
        connect(m_pBpmLockAction, &QAction::triggered, this, &WTrackMenu::slotLockBpm);
        connect(m_pBpmUnlockAction, &QAction::triggered, this, &WTrackMenu::slotUnlockBpm);
        // andy-custom CP162 (IDEA-27): "this BPM is mine" - independent of the lock
        // (the lock also freezes the beat grid).
        m_pBpmApproveAction = make_parented<QAction>(tr("Approve BPM"), m_pBPMMenu);
        m_pBpmRemoveApprovalAction =
                make_parented<QAction>(tr("Remove BPM approval"), m_pBPMMenu);
        connect(m_pBpmApproveAction, &QAction::triggered, this, &WTrackMenu::slotApproveBpm);
        connect(m_pBpmRemoveApprovalAction,
                &QAction::triggered,
                this,
                &WTrackMenu::slotRemoveBpmApproval);
        // andy-custom IDEA-29 step 3: plain grid without ONEs (waltz etc.)
        m_pNoOnesAction = make_parented<QAction>(tr("Not 4/4 (no downbeats)"), m_pBPMMenu);
        m_pNoOnesAction->setCheckable(true);
        m_pNoOnesAction->setToolTip(
                tr("Plain beat grid without downbeats, e.g. for a waltz. "
                   "Songs tagged Waltz / Waltzy / beatWaltz start like this."));
        connect(m_pNoOnesAction, &QAction::triggered, this, &WTrackMenu::slotToggleNoOnes);
        // andy-custom IDEA-29 step 4: one approval level = BPM + grid + ONEs.
        m_pGridApproveAction = make_parented<QAction>(
                tr("Approve grid (BPM + grid + downbeats)"), m_pBPMMenu);
        // No setShortcut() here: a second action with Ctrl+Shift+K (the app-wide
        // one in Options) would make the key ambiguous while this menu is open.
        m_pGridApproveAction->setToolTip(
                tr("Approves BPM, beat grid and downbeats together (Ctrl+Shift+K = the playing deck, Ctrl+Alt+K = the library selection)"));
        m_pGridRemoveApprovalAction =
                make_parented<QAction>(tr("Remove grid approval"), m_pBPMMenu);
        connect(m_pGridApproveAction, &QAction::triggered, this, &WTrackMenu::slotApproveGrid);
        connect(m_pGridRemoveApprovalAction,
                &QAction::triggered,
                this,
                &WTrackMenu::slotRemoveGridApproval);

        //BPM edit actions
        m_pBpmDoubleAction = make_parented<QAction>(tr("Double BPM"), m_pBPMMenu);
        storeActionTextAndScaleInProperties(m_pBpmDoubleAction, 2.0);
        m_pBpmHalveAction = make_parented<QAction>(tr("Halve BPM"), m_pBPMMenu);
        storeActionTextAndScaleInProperties(m_pBpmHalveAction, 0.5);
        m_pBpmTwoThirdsAction = make_parented<QAction>(tr("2/3 BPM"), m_pBPMMenu);
        storeActionTextAndScaleInProperties(m_pBpmTwoThirdsAction, 2.0 / 3.0);
        m_pBpmThreeFourthsAction = make_parented<QAction>(tr("3/4 BPM"), m_pBPMMenu);
        storeActionTextAndScaleInProperties(m_pBpmThreeFourthsAction, 3.0 / 4.0);
        m_pBpmFourThirdsAction = make_parented<QAction>(tr("4/3 BPM"), m_pBPMMenu);
        storeActionTextAndScaleInProperties(m_pBpmFourThirdsAction, 4.0 / 3.0);
        m_pBpmThreeHalvesAction = make_parented<QAction>(tr("3/2 BPM"), m_pBPMMenu);
        storeActionTextAndScaleInProperties(m_pBpmThreeHalvesAction, 3.0 / 2.0);

        connect(m_pBpmDoubleAction, &QAction::triggered, this, [this] {
            slotScaleBpm(mixxx::Beats::BpmScale::Double);
        });
        connect(m_pBpmHalveAction, &QAction::triggered, this, [this] {
            slotScaleBpm(mixxx::Beats::BpmScale::Halve);
        });
        connect(m_pBpmTwoThirdsAction, &QAction::triggered, this, [this] {
            slotScaleBpm(mixxx::Beats::BpmScale::TwoThirds);
        });
        connect(m_pBpmThreeFourthsAction, &QAction::triggered, this, [this] {
            slotScaleBpm(mixxx::Beats::BpmScale::ThreeFourths);
        });
        connect(m_pBpmFourThirdsAction, &QAction::triggered, this, [this] {
            slotScaleBpm(mixxx::Beats::BpmScale::FourThirds);
        });
        connect(m_pBpmThreeHalvesAction, &QAction::triggered, this, [this] {
            slotScaleBpm(mixxx::Beats::BpmScale::ThreeHalves);
        });

        m_pBpmResetAction = make_parented<QAction>(tr("Clear BPM and Beatgrid"), m_pBPMMenu);
        connect(m_pBpmResetAction,
                &QAction::triggered,
                this,
                &WTrackMenu::slotClearBeats);

        m_pBpmUndoAction = make_parented<QAction>(tr("Undo last BPM/beats change"), m_pBPMMenu);
        connect(m_pBpmUndoAction,
                &QAction::triggered,
                this,
                &WTrackMenu::slotUndoBeatsChange);
    }

    if (!m_pTrackModel && featureIsEnabled(Feature::BPM)) {
        m_pTranslateBeatsHalf = make_parented<QAction>(tr("Shift Beatgrid Half Beat"), m_pBPMMenu);
        storeActionTextAndScaleInProperties(m_pTranslateBeatsHalf, 2.0);

        connect(m_pTranslateBeatsHalf, &QAction::triggered, this, [this] {
            slotTranslateBeatsHalf();
        });
    }

    if (featureIsEnabled(Feature::Analyze)) {
        m_pAnalyzeAction = make_parented<QAction>(tr("Analyze"), this);
        connect(m_pAnalyzeAction, &QAction::triggered, this, &WTrackMenu::slotAnalyze);

        m_pReanalyzeAction = make_parented<QAction>(tr("Reanalyze"), this);
        connect(m_pReanalyzeAction, &QAction::triggered, this, &WTrackMenu::slotReanalyze);

        m_pReanalyzeConstBpmAction = make_parented<QAction>(tr("Reanalyze (constant BPM)"), this);
        connect(m_pReanalyzeConstBpmAction,
                &QAction::triggered,
                this,
                &WTrackMenu::slotReanalyzeWithFixedTempo);

        m_pReanalyzeVarBpmAction = make_parented<QAction>(tr("Reanalyze (variable BPM)"), this);
        connect(m_pReanalyzeVarBpmAction,
                &QAction::triggered,
                this,
                &WTrackMenu::slotReanalyzeWithVariableTempo);
    }

    // This action is only usable when m_deckGroup is set. That is true only
    // for WTrackmenu instantiated by WTrackProperty and other deck widgets, thus
    // don't create it if a track model is set.
    if (!m_pTrackModel && featureIsEnabled(Feature::UpdateReplayGainFromPregain)) {
        m_pUpdateReplayGainAct = make_parented<QAction>(
                tr("Update ReplayGain from Deck Gain"), m_pClearMetadataMenu);
        connect(m_pUpdateReplayGainAct,
                &QAction::triggered,
                this,
                &WTrackMenu::slotUpdateReplayGainFromPregain);
    }

    if (featureIsEnabled(Feature::Color)) {
        ColorPaletteSettings colorPaletteSettings(m_pConfig);
        m_pColorPickerAction = make_parented<WColorPickerAction>(WColorPicker::Option::AllowNoColor,
                colorPaletteSettings.getTrackColorPalette(),
                m_pColorMenu);
        m_pColorPickerAction->setObjectName("TrackColorPickerAction");
        connect(m_pColorPickerAction,
                &WColorPickerAction::colorPicked,
                this,
                &WTrackMenu::slotColorPicked);
    }
}

void WTrackMenu::setupActions() {
    addSeparator();
    if (featureIsEnabled(Feature::SearchRelated)) {
        addMenu(m_pSearchRelatedMenu);
    }

    // andy-custom: right next to the tag-based "search related tracks", because it
    // answers the same question by a different route.
    if (featureIsEnabled(Feature::FindSimilar)) {
        addAction(m_pFindSimilarAct);
    }

    // andy-custom: the live stem swap belongs with the other "get me a different
    // version of this track" entries.
    if (featureIsEnabled(Feature::SwapWithStem)) {
        addAction(m_pSwapWithStemAct);
    }

    if (featureIsEnabled(Feature::SelectInLibrary)) {
        addAction(m_pSelectInLibraryAct);
    }

    if (featureIsEnabled(Feature::SearchRelated) ||
            featureIsEnabled(Feature::FindSimilar) ||
            featureIsEnabled(Feature::SwapWithStem) ||
            featureIsEnabled(Feature::SelectInLibrary)) {
        addSeparator();
    }

    addMenu(m_pCrowdRatingMenu);
    addSeparator();

    if (featureIsEnabled(Feature::AutoDJ)) {
        addAction(m_pAutoDJBottomAct);
        addAction(m_pAutoDJTopAct);
        addAction(m_pAutoDJReplaceAct);
        addSeparator();
    }

    if (featureIsEnabled(Feature::LoadTo)) {
        addMenu(m_pLoadToMenu);
        addSeparator();
    }

    if (featureIsEnabled(Feature::Playlist)) {
        addMenu(m_pPlaylistMenu);
    }

    if (featureIsEnabled(Feature::Crate)) {
        addMenu(m_pCrateMenu);
    }

    if (featureIsEnabled(Feature::Remove)) {
        if (m_pTrackModel->hasCapabilities(TrackModel::Capability::Remove)) {
            addAction(m_pRemoveAct);
        }
        if (m_pTrackModel->hasCapabilities(TrackModel::Capability::RemovePlaylist)) {
            addAction(m_pRemovePlaylistAct);
        }
        if (m_pTrackModel->hasCapabilities(TrackModel::Capability::RemoveCrate)) {
            addAction(m_pRemoveCrateAct);
        }
        // Playlists and the Auto DJ queue (which only has Capability::Remove)
        if (dynamic_cast<PlaylistTableModel*>(m_pTrackModel)) {
            addAction(m_pReplaceWithCounterpartAct);
        }
    }

    addSeparator();

    if (featureIsEnabled(Feature::BPM)) {
        if (m_pLibrary) {
            m_pBPMMenu->addAction(m_pBpmApproveAction);
            m_pBPMMenu->addAction(m_pBpmRemoveApprovalAction);
            m_pBPMMenu->addSeparator();
        }
        if (mixxx::bargrid::Store::instance()) {
            if (m_pLibrary) {
                m_pBPMMenu->addAction(m_pGridApproveAction); // andy-custom IDEA-29 step 4
                m_pBPMMenu->addAction(m_pGridRemoveApprovalAction);
            }
            m_pBPMMenu->addAction(m_pNoOnesAction); // andy-custom IDEA-29
            m_pBPMMenu->addSeparator();
        }
        m_pBPMMenu->addAction(m_pBpmHalveAction);
        m_pBPMMenu->addAction(m_pBpmTwoThirdsAction);
        m_pBPMMenu->addAction(m_pBpmThreeFourthsAction);
        m_pBPMMenu->addAction(m_pBpmFourThirdsAction);
        m_pBPMMenu->addAction(m_pBpmThreeHalvesAction);
        m_pBPMMenu->addAction(m_pBpmDoubleAction);
        if (m_pTranslateBeatsHalf) {
            m_pBPMMenu->addSeparator();
            m_pBPMMenu->addAction(m_pTranslateBeatsHalf);
        }
        m_pBPMMenu->addSeparator();
        m_pBPMMenu->addAction(m_pBpmLockAction);
        m_pBPMMenu->addAction(m_pBpmUnlockAction);
        m_pBPMMenu->addSeparator();
        m_pBPMMenu->addAction(m_pBpmResetAction);
        m_pBPMMenu->addAction(m_pBpmUndoAction);

        addMenu(m_pBPMMenu);
    }

    if (featureIsEnabled(Feature::Metadata)) {
        addAction(m_pStarRatingAction);
    }

    if (featureIsEnabled(Feature::Color)) {
        m_pColorMenu->addAction(m_pColorPickerAction);
        addMenu(m_pColorMenu);
    }

    if (featureIsEnabled(Feature::Metadata)) {
        m_pMetadataMenu->addAction(m_pRateOrTagForFilesAct);
        m_pMetadataMenu->addSeparator();
        m_pMetadataMenu->addAction(m_pImportMetadataFromFileAct);
        m_pMetadataMenu->addAction(m_pImportFromOriginalTrackAct);
        m_pMetadataMenu->addAction(m_pCopyCoverFromOriginalTrackAct);
        m_pMetadataMenu->addAction(m_pImportMetadataFromMusicBrainzAct);
        m_pMetadataMenu->addAction(m_pExportMetadataAct);

        for (const auto& updateInExternalTrackCollection :
                std::as_const(m_updateInExternalTrackCollections)) {
            m_pMetadataUpdateExternalCollectionsMenu->addAction(
                    updateInExternalTrackCollection.pAction);
        }
        if (!m_pMetadataUpdateExternalCollectionsMenu->isEmpty()) {
            m_pMetadataMenu->addMenu(m_pMetadataUpdateExternalCollectionsMenu);
            // Enable/disable entries depending on the connection status
            // that may change at runtime.
            connect(m_pMetadataUpdateExternalCollectionsMenu,
                    &QMenu::aboutToShow,
                    this,
                    [this] {
                        for (const auto& updateInExternalTrackCollection :
                                std::as_const(m_updateInExternalTrackCollections)) {
                            updateInExternalTrackCollection.pAction->setEnabled(
                                    updateInExternalTrackCollection
                                            .pExternalTrackCollection
                                            ->isConnected());
                        }
                    });
        }

        m_pMetadataMenu->addMenu(m_pCoverMenu);
        if (featureIsEnabled(Feature::FindOnWeb)) {
            m_pMetadataMenu->addMenu(m_pFindOnWebMenu);
        }

        addSeparator();
        addMenu(m_pMetadataMenu);
        addAction(m_pMarkPlayedAction);
        addAction(m_pMarkUnplayedAction);

        m_pHotcueMenu->addAction(m_pSortHotcuesByPositionCompressAction);
        m_pHotcueMenu->addAction(m_pSortHotcuesByPositionAction);
        addMenu(m_pHotcueMenu);
    }

    if (featureIsEnabled(Feature::Reset)) {
        m_pClearMetadataMenu->addAction(m_pClearBeatsAction);
        m_pClearMetadataMenu->addAction(m_pClearPlayCountAction);
        m_pClearMetadataMenu->addAction(m_pClearRatingAction);
        m_pClearMetadataMenu->addAction(m_pClearCommentAction);
        m_pClearMetadataMenu->addAction(m_pClearMainCueAction);
        m_pClearMetadataMenu->addAction(m_pClearHotCuesAction);
        m_pClearMetadataMenu->addAction(m_pClearIntroCueAction);
        m_pClearMetadataMenu->addAction(m_pClearOutroCueAction);
        m_pClearMetadataMenu->addAction(m_pClearLoopsAction);
        m_pClearMetadataMenu->addAction(m_pClearKeyAction);
        m_pClearMetadataMenu->addAction(m_pClearReplayGainAction);
        m_pClearMetadataMenu->addAction(m_pClearWaveformAction);
        m_pClearMetadataMenu->addSeparator();
        m_pClearMetadataMenu->addSeparator();
        m_pClearMetadataMenu->addAction(m_pClearAllMetadataAction);
        addMenu(m_pClearMetadataMenu);
    }

    if (featureIsEnabled(Feature::Analyze)) {
        m_pAnalyzeMenu->addAction(m_pAnalyzeAction);
        m_pAnalyzeMenu->addAction(m_pReanalyzeAction);
        m_pAnalyzeMenu->addAction(m_pReanalyzeConstBpmAction);
        m_pAnalyzeMenu->addAction(m_pReanalyzeVarBpmAction);
        addMenu(m_pAnalyzeMenu);
    }

    // This action is created only for menus instantiated by deck widgets (e.g.
    // WTrackProperty) and if UpdateReplayGainFromPregain is supported.
    if (m_pUpdateReplayGainAct) {
        addAction(m_pUpdateReplayGainAct);
    }

    addSeparator();

    if (featureIsEnabled(Feature::HideUnhidePurge)) {
        if (m_pTrackModel->hasCapabilities(TrackModel::Capability::Hide)) {
            addAction(m_pHideAct);
        }
        if (m_pTrackModel->hasCapabilities(TrackModel::Capability::Unhide)) {
            addAction(m_pUnhideAct);
        }
        if (m_pTrackModel->hasCapabilities(TrackModel::Capability::Purge)) {
            addAction(m_pPurgeAct);
        }
    }

    if (featureIsEnabled(Feature::RemoveFromDisk)) {
#if QT_VERSION >= QT_VERSION_CHECK(5, 15, 0)
        addAction(m_pRemoveFromDiskAct);
#else
        m_pRemoveFromDiskMenu->addAction(m_pRemoveFromDiskAct);
        addMenu(m_pRemoveFromDiskMenu);
#endif
    }

    if (featureIsEnabled(Feature::FileBrowser)) {
        addAction(m_pFileBrowserAct);
    }

    if (featureIsEnabled(Feature::Properties)) {
        addSeparator();
        addAction(m_pPropertiesAct);
    }
}

std::pair<bool, bool> WTrackMenu::getTrackBpmLockStates() const {
    bool anyBpmLocked = false;
    bool anyBpmNotLocked = false;
    if (m_pTrackModel) {
        const int column = m_pTrackModel->fieldIndex(LIBRARYTABLE_BPM_LOCK);
        for (const auto& trackIndex : m_trackIndexList) {
            QModelIndex bpmLockedIndex = trackIndex.sibling(trackIndex.row(), column);
            if (bpmLockedIndex.data().toBool()) {
                anyBpmLocked = true;
            } else {
                anyBpmNotLocked = true;
            }
            if (anyBpmLocked && anyBpmNotLocked) {
                break;
            }
        }
    } else if (m_pTrack) {
        anyBpmLocked = m_pTrack->isBpmLocked();
        anyBpmNotLocked = !anyBpmLocked;
    }
    return std::pair<bool, bool>(anyBpmLocked, anyBpmNotLocked);
}

int WTrackMenu::getCommonTrackRating() const {
    VERIFY_OR_DEBUG_ASSERT(!isEmpty()) {
        return 0;
    }
    int commonRating = 0;
    if (m_pTrackModel) {
        const int column =
                m_pTrackModel->fieldIndex(LIBRARYTABLE_RATING);
        commonRating = m_trackIndexList.first()
                               .sibling(m_trackIndexList.first().row(), column)
                               .data()
                               .value<StarRating>()
                               .starCount();
        for (const auto& trackIndex : m_trackIndexList) {
            const auto otherRating =
                    trackIndex.sibling(trackIndex.row(), column)
                            .data()
                            .value<StarRating>()
                            .starCount();
            if (commonRating != otherRating) {
                // Multiple, different ratings
                return 0;
            }
        }
    } else {
        if (!m_pTrack) {
            return 0;
        }
        commonRating = m_pTrack->getRating();
    }
    return commonRating;
}

std::optional<std::optional<mixxx::RgbColor>> WTrackMenu::getCommonTrackColor() const {
    VERIFY_OR_DEBUG_ASSERT(!isEmpty()) {
        return std::nullopt;
    }
    std::optional<mixxx::RgbColor> commonColor;
    if (m_pTrackModel) {
        const int column =
                m_pTrackModel->fieldIndex(LIBRARYTABLE_COLOR);
        commonColor = mixxx::RgbColor::fromQVariant(
                m_trackIndexList.first().sibling(m_trackIndexList.first().row(), column).data());
        for (const auto& trackIndex : m_trackIndexList) {
            const auto otherColor = mixxx::RgbColor::fromQVariant(
                    trackIndex.sibling(trackIndex.row(), column).data());
            if (commonColor != otherColor) {
                // Multiple, different colors
                return std::nullopt;
            }
        }
    } else {
        if (!m_pTrack) {
            return std::nullopt;
        }
        commonColor = m_pTrack->getColor();
    }
    return make_optional(commonColor);
}

CoverInfo WTrackMenu::getCoverInfoOfLastTrack() const {
    VERIFY_OR_DEBUG_ASSERT(!isEmpty()) {
        return CoverInfo();
    }
    if (m_pTrackModel) {
        const QModelIndex lastIndex = m_trackIndexList.last();
        CoverInfo coverInfo;
        coverInfo.source = static_cast<CoverInfo::Source>(
                lastIndex
                        .sibling(
                                lastIndex.row(),
                                m_pTrackModel->fieldIndex(LIBRARYTABLE_COVERART_SOURCE))
                        .data()
                        .toInt());
        coverInfo.type = static_cast<CoverInfo::Type>(
                lastIndex
                        .sibling(
                                lastIndex.row(),
                                m_pTrackModel->fieldIndex(LIBRARYTABLE_COVERART_TYPE))
                        .data()
                        .toInt());
        coverInfo.color = mixxx::RgbColor::fromQVariant(
                lastIndex
                        .sibling(
                                lastIndex.row(),
                                m_pTrackModel->fieldIndex(LIBRARYTABLE_COVERART_COLOR))
                        .data());
        const auto imageDigest =
                lastIndex
                        .sibling(
                                lastIndex.row(),
                                m_pTrackModel->fieldIndex(LIBRARYTABLE_COVERART_DIGEST))
                        .data()
                        .toByteArray();
        const auto legacyHash =
                lastIndex
                        .sibling(
                                lastIndex.row(),
                                m_pTrackModel->fieldIndex(LIBRARYTABLE_COVERART_HASH))
                        .data()
                        .toUInt();
        coverInfo.setImageDigest(imageDigest, legacyHash);
        coverInfo.coverLocation =
                lastIndex
                        .sibling(
                                lastIndex.row(),
                                m_pTrackModel->fieldIndex(LIBRARYTABLE_COVERART_LOCATION))
                        .data()
                        .toString();
        coverInfo.trackLocation =
                lastIndex
                        .sibling(
                                lastIndex.row(),
                                m_pTrackModel->fieldIndex(TRACKLOCATIONSTABLE_LOCATION))
                        .data()
                        .toString();
        return coverInfo;
    } else if (m_pTrack) {
        return m_pTrack->getCoverInfoWithLocation();
    } else {
        // No track, no track model
        return CoverInfo();
    }
}

void WTrackMenu::generateTrackLoadMenu(const QString& group,
        const QString& label,
        TrackPointer pTrack,
        QMenu* pParentMenu,
        bool primaryDeck,
        bool enabled) {
#ifdef __STEM__
    if (pTrack && !pTrack->hasStreamInfoFromSource()) {
        // The stem metadata are loaded on stream info refresh, which occurs
        // when the file gets loaded for the time in the session. If there is no
        // stream info from source, when open the file, which lead to loading
        // the stem manifest.
        mixxx::AudioSource::OpenParams config;
        config.setChannelCount(mixxx::kMaxEngineChannelInputCount);
        SoundSourceProxy(pTrack).openAudioSource(config);
    }
    if (enabled && pTrack && pTrack->hasStem()) {
        auto* pStemMenu = new WTrackStemMenu(
                label, pParentMenu, primaryDeck, group, pTrack->getStemInfo());
        connect(pStemMenu,
                &WTrackStemMenu::selectedStem,
                this,
                [this](const QString& group, mixxx::StemChannelSelection stemMask) {
                    loadSelectionToGroup(group, stemMask);
                    close();
                });
        pParentMenu->addMenu(pStemMenu);
    } else
#else
    Q_UNUSED(pTrack)
    Q_UNUSED(primaryDeck)
#endif
    {
        QAction* pAction = new QAction(label, this);
        pAction->setEnabled(enabled);
        pParentMenu->addAction(pAction);
        connect(pAction, &QAction::triggered, this, [this, group] { loadSelectionToGroup(group); });
    }
}

void WTrackMenu::updateMenus() {
    if (isEmpty()) {
        return;
    }

    if (m_pLoadToMenu) {
        m_pLoadToMenu->clear();
    }

    // Gray out some stuff if multiple songs were selected.
    const bool singleTrackSelected = getTrackCount() == 1;

    auto pTrack = getFirstTrackPointer();
    VERIFY_OR_DEBUG_ASSERT(pTrack) {
        return;
    }

    if (featureIsEnabled(Feature::SearchRelated)) {
        m_bSearchRelatedMenuLoaded = false;
    }

    if (featureIsEnabled(Feature::FindOnWeb)) {
        m_bFindOnWebMenuLoaded = false;
    }

    if (featureIsEnabled(Feature::LoadTo)) {
        // Enable menus only for single track
        int iNumDecks = static_cast<int>(m_pNumDecks.get());
        m_pDeckMenu->clear();
        m_pDeckMenu->setEnabled(singleTrackSelected);
        if (singleTrackSelected && iNumDecks > 0) {
            for (int i = 1; i <= iNumDecks; ++i) {
                // PlayerManager::groupForDeck is 0-indexed.
                QString deckGroup = PlayerManager::groupForDeck(i - 1);
                bool deckPlaying = ControlObject::get(
                                           ConfigKey(deckGroup, "play")) > 0.0;
                bool allowLoadTrackIntoPlayingDeck = false;
                if (m_pConfig->exists(kConfigKeyLoadWhenDeckPlaying)) {
                    int loadWhenDeckPlaying =
                            m_pConfig->getValueString(kConfigKeyLoadWhenDeckPlaying).toInt();
                    switch (static_cast<LoadWhenDeckPlaying>(loadWhenDeckPlaying)) {
                    case LoadWhenDeckPlaying::Allow:
                    case LoadWhenDeckPlaying::AllowButStopDeck:
                        allowLoadTrackIntoPlayingDeck = true;
                        break;
                    case LoadWhenDeckPlaying::Reject:
                        break;
                    }
                } else {
                    // support older version of this flag
                    allowLoadTrackIntoPlayingDeck = m_pConfig->getValue<bool>(
                            ConfigKey("[Controls]", "AllowTrackLoadToPlayingDeck"));
                }
                bool deckEnabled =
                        (!deckPlaying || allowLoadTrackIntoPlayingDeck) &&
                        singleTrackSelected;
                generateTrackLoadMenu(deckGroup,
                        tr("Deck %1").arg(i),
                        pTrack,
                        m_pDeckMenu,
                        true,
                        deckEnabled);
            }
        }
        m_pLoadToMenu->addMenu(m_pDeckMenu);

        int iNumSamplers = static_cast<int>(m_pNumSamplers.get());
        const int maxSamplersPerMenu = 16;
        m_pSamplerMenu->clear();
        m_pSamplerMenu->setEnabled(singleTrackSelected);
        if (singleTrackSelected && iNumSamplers > 0) {
            QMenu* pMenu = m_pSamplerMenu;
            int samplersInMenu = 0;
            for (int i = 1; i <= iNumSamplers; ++i) {
                if (samplersInMenu == maxSamplersPerMenu) {
                    samplersInMenu = 0;
                    int limit = iNumSamplers > i + 15 ? i + 15 : iNumSamplers;
                    const QString label = samplerTrString(i) + QStringLiteral("- %1").arg(limit);
                    pMenu = make_parented<QMenu>(label, m_pSamplerMenu);
                    m_pSamplerMenu->addMenu(pMenu);
                }
                samplersInMenu++;
                // PlayerManager::groupForSampler is 0-indexed.
                QString samplerGroup = PlayerManager::groupForSampler(i - 1);
                bool samplerPlaying = ControlObject::get(
                                              ConfigKey(samplerGroup, "play")) > 0.0;
                bool samplerEnabled = !samplerPlaying && singleTrackSelected;

                generateTrackLoadMenu(samplerGroup,
                        samplerTrString(i),
                        pTrack,
                        pMenu,
                        false,
                        samplerEnabled);
            }
        }
        m_pLoadToMenu->addMenu(m_pSamplerMenu);

        if (m_pNumPreviewDecks.get() > 0.0) {
            // currently there is only one preview deck so just map it here.
            generateTrackLoadMenu(PlayerManager::groupForPreviewDeck(0),
                    tr("Preview Deck"),
                    pTrack,
                    m_pLoadToMenu,
                    false);
        }
    }

    if (featureIsEnabled(Feature::Playlist)) {
        // Playlist menu is lazy loaded on hover by slotPopulatePlaylistMenu
        // to avoid unnecessary database queries
        m_bPlaylistMenuLoaded = false;
        // Each time the track menu opens, start from the short list again.
        m_bPlaylistMenuShowAll = false;
    }

    if (featureIsEnabled(Feature::Crate)) {
        // Crate menu is lazy loaded on hover by slotPopulateCrateMenu
        // to avoid unnecessary database queries
        m_bCrateMenuLoaded = false;
    }

    if (featureIsEnabled(Feature::Remove)) {
        bool locked = m_pTrackModel->hasCapabilities(TrackModel::Capability::Locked);
        if (m_pTrackModel->hasCapabilities(TrackModel::Capability::Remove)) {
            m_pRemoveAct->setEnabled(!locked);
        }
        if (m_pTrackModel->hasCapabilities(TrackModel::Capability::RemovePlaylist)) {
            m_pRemovePlaylistAct->setEnabled(!locked);
        }
        if (m_pTrackModel->hasCapabilities(TrackModel::Capability::RemoveCrate)) {
            m_pRemoveCrateAct->setEnabled(!locked);
        }
        if (dynamic_cast<PlaylistTableModel*>(m_pTrackModel)) {
            updateReplaceWithCounterpartAction(locked, singleTrackSelected ? pTrack : nullptr);
        }
    }

    if (featureIsEnabled(Feature::Metadata)) {
        m_pImportMetadataFromMusicBrainzAct->setEnabled(singleTrackSelected);

        // Only offer the stem import if the selection actually contains stem
        // files. Checked on the track refs so no track has to be loaded.
        bool anyStemSelected = false;
        const QList<TrackRef> trackRefs = getTrackRefs();
        for (const auto& trackRef : trackRefs) {
            if (mixxx::stemoriginal::isStemFileLocation(trackRef.getLocation())) {
                anyStemSelected = true;
                break;
            }
        }
        m_pImportFromOriginalTrackAct->setEnabled(anyStemSelected);
        m_pCopyCoverFromOriginalTrackAct->setEnabled(anyStemSelected);

        // We use the last selected track for the cover art context to be
        // consistent with selectionChanged above.
        m_pCoverMenu->setCoverArt(getCoverInfoOfLastTrack());
        m_pMetadataMenu->addMenu(m_pCoverMenu);
    }

    if (featureIsEnabled(Feature::Analyze)) {
        bool useFixedTempo = m_pConfig->getValue<bool>(
                ConfigKey("[BPM]", "BeatDetectionFixedTempoAssumption"));
        // Since we already have a 'Reanalyze' action that uses the configured
        // default, we hide the redundant menu as per suggestion:
        // https://github.com/mixxxdj/mixxx/pull/10931#issuecomment-1262559750
        m_pReanalyzeConstBpmAction->setVisible(!useFixedTempo);
        m_pReanalyzeVarBpmAction->setVisible(useFixedTempo);
    }

    if (featureIsEnabled(Feature::Reset) ||
            featureIsEnabled(Feature::BPM)) {
        bool anyBpmLocked;
        bool anyBpmNotLocked;
        std::tie(anyBpmLocked, anyBpmNotLocked) = getTrackBpmLockStates();
        if (featureIsEnabled(Feature::Reset)) {
            m_pClearBeatsAction->setEnabled(!anyBpmLocked);
        }
        if (featureIsEnabled(Feature::BPM)) {
            m_pBpmUnlockAction->setEnabled(anyBpmLocked);
            m_pBpmLockAction->setEnabled(anyBpmNotLocked);
            m_pBpmDoubleAction->setEnabled(!anyBpmLocked);
            m_pBpmHalveAction->setEnabled(!anyBpmLocked);
            m_pBpmTwoThirdsAction->setEnabled(!anyBpmLocked);
            m_pBpmThreeFourthsAction->setEnabled(!anyBpmLocked);
            m_pBpmFourThirdsAction->setEnabled(!anyBpmLocked);
            m_pBpmThreeHalvesAction->setEnabled(!anyBpmLocked);
            m_pBpmResetAction->setEnabled(!anyBpmLocked);
            m_pBpmUndoAction->setEnabled(!anyBpmLocked && canUndoBeatsChange());
            // andy-custom IDEA-29: checked = the (first) track has no ONEs.
            if (mixxx::bargrid::Store::instance()) {
                const TrackPointer pFirst = getFirstTrackPointer();
                m_pNoOnesAction->setChecked(pFirst &&
                        mixxx::bargrid::barsForTrack(*pFirst).resolved.mode ==
                                mixxx::bargrid::Mode::NoOnes);
            }

            // Append scaled BPM preview for single selection
            // TODO ... and multiple tracks with same BPM.
            // See DlgTrackInfoMulti
            if (singleTrackSelected) {
                const double bpm = pTrack->getBpm();
                appendBpmPreviewtoBpmAction(m_pBpmDoubleAction, bpm);
                appendBpmPreviewtoBpmAction(m_pBpmHalveAction, bpm);
                appendBpmPreviewtoBpmAction(m_pBpmTwoThirdsAction, bpm);
                appendBpmPreviewtoBpmAction(m_pBpmThreeFourthsAction, bpm);
                appendBpmPreviewtoBpmAction(m_pBpmFourThirdsAction, bpm);
                appendBpmPreviewtoBpmAction(m_pBpmThreeHalvesAction, bpm);
            }
        }
    }

    // This action is created only for menus instantiated by deck widgets (e.g.
    // WTrackProperty) and if UpdateReplayGainFromPregain is supported.
    // Disable it if no deck group was set.
    if (m_pUpdateReplayGainAct) {
        m_pUpdateReplayGainAct->setEnabled(!m_deckGroup.isEmpty());
    }

    if (m_pTranslateBeatsHalf) {
        m_pTranslateBeatsHalf->setEnabled(!m_deckGroup.isEmpty());
    }

    if (featureIsEnabled(Feature::Color)) {
        m_pColorPickerAction->setColorPalette(
                ColorPaletteSettings(m_pConfig).getTrackColorPalette());

        // Resize Menu to fit changed palette
        QResizeEvent resizeEvent(QSize(), m_pColorMenu->size());
        qApp->sendEvent(m_pColorMenu, &resizeEvent);

        const auto commonColor = getCommonTrackColor();
        if (commonColor) {
            m_pColorPickerAction->setSelectedColor(*commonColor);
        } else {
            m_pColorPickerAction->resetSelectedColor();
        }
    }

    if (featureIsEnabled(Feature::HideUnhidePurge)) {
        bool locked = m_pTrackModel->hasCapabilities(TrackModel::Capability::Locked);
        // Note: Hide action is enabled regardless the locked state.
        // Like in Tracks, in locked playlists A confirmation dialog pops up:
        // "Hiding track ... will remove it from the following playlists: ..."
        if (m_pTrackModel->hasCapabilities(TrackModel::Capability::Unhide)) {
            m_pUnhideAct->setEnabled(!locked);
        }
        if (m_pTrackModel->hasCapabilities(TrackModel::Capability::Purge)) {
            m_pPurgeAct->setEnabled(!locked);
        }
    }

    if (featureIsEnabled(Feature::RemoveFromDisk)) {
        if (m_pTrackModel) {
            bool locked = m_pTrackModel->hasCapabilities(TrackModel::Capability::Locked);
            if (m_pTrackModel->hasCapabilities(TrackModel::Capability::RemoveFromDisk)) {
                m_pRemoveFromDiskAct->setEnabled(!locked);
            }
        }
    }

    if (featureIsEnabled(Feature::SelectInLibrary)) {
        bool enabled = false;
        if (m_pTrack) {
            enabled = m_pLibrary->isTrackIdInCurrentLibraryView(m_pTrack->getId());
        }
        m_pSelectInLibraryAct->setEnabled(enabled);
    }

    if (featureIsEnabled(Feature::FindSimilar)) {
        // One seed, one result list. And a track the index knows nothing about would
        // silently return somebody else's neighbours, so say why it is unavailable
        // instead of offering it.
        // A stem file borrows its original's vector (Andy, 2026-09-23).
        const TrackId seedId = (singleTrackSelected && pTrack)
                ? m_pLibrary->similaritySeedFor(*pTrack)
                : TrackId();
        const bool hasVector = seedId.isValid();
        m_pFindSimilarAct->setEnabled(hasVector);
        if (!singleTrackSelected) {
            m_pFindSimilarAct->setText(tr("Find Similar"));
        } else if (!hasVector) {
            m_pFindSimilarAct->setText(tr("Find Similar (no similarity data)"));
        } else if (seedId != pTrack->getId()) {
            m_pFindSimilarAct->setText(tr("Find Similar (via original track)"));
        } else {
            m_pFindSimilarAct->setText(tr("Find Similar"));
        }
    }

    if (featureIsEnabled(Feature::SwapWithStem)) {
        // Only meaningful from a deck (we need a position to transfer) and only
        // for a single track that actually has a counterpart in the library.
        bool swapEnabled = false;
        QString swapText = tr("Swap with Stem Track");
        if (!singleTrackSelected || !pTrack) {
            // keep the plain label, disabled
        } else if (m_deckGroup.isEmpty()) {
            swapText = tr("Swap with Stem Track (only from a deck)");
        } else if (s_stemSwapInFlight) {
            swapText = tr("Swap with Stem Track (preparing...)");
        } else {
            const bool isStem =
                    mixxx::stemoriginal::isStemFileLocation(pTrack->getLocation());
            auto* pTrackCollectionManager = m_pLibrary->trackCollectionManager();
            if (pTrackCollectionManager) {
                const QSqlDatabase database =
                        pTrackCollectionManager->internalCollection()->database();
                const TrackId counterpartId =
                        mixxx::stemoriginal::findCounterpartTrackId(database,
                                *pTrack,
                                isStem ? mixxx::stemoriginal::Counterpart::Original
                                       : mixxx::stemoriginal::Counterpart::Stem);
                swapEnabled = counterpartId.isValid();
            }
            if (!swapEnabled) {
                swapText = isStem
                        ? tr("Swap with Original Track (none found)")
                        : tr("Swap with Stem Track (none found)");
            } else {
                const bool deckPlaying =
                        ControlObject::get(ConfigKey(m_deckGroup, QStringLiteral("play"))) > 0.0;
                if (deckPlaying) {
                    swapText = isStem ? tr("Swap with Original Track")
                                      : tr("Swap with Stem Track");
                } else {
                    swapText = isStem ? tr("Replace with Original Track")
                                      : tr("Replace with Stem Track");
                }
            }
        }
        m_pSwapWithStemAct->setEnabled(swapEnabled);
        m_pSwapWithStemAct->setText(swapText);
    }

    {
        const CrowdRatingSession* pSession = CrowdRatingSession::instance();
        const bool sessionActive = pSession && pSession->isActive();
        m_pCrowdRatingMenu->menuAction()->setVisible(sessionActive);
        if (sessionActive) {
            m_pCrowdRatingMenu->setTitle(tr("Crowd Rating (%1)").arg(pSession->eventName()));
        }
    }

    if (featureIsEnabled(Feature::Metadata)) {
        // Might be needed to resize Menu to fit the star rating
        // QResizeEvent resizeEvent(QSize(), m_pStarRatingAction->sizeHint());
        // qApp->sendEvent(m_pStarRatingAction, &resizeEvent);
        m_pStarRatingAction->setRating(getCommonTrackRating());
    }

    if (featureIsEnabled(Feature::Properties)) {
        m_pPropertiesAct->setEnabled(true);
    }

    if (featureIsEnabled(Feature::FindOnWeb)) {
        m_pFindOnWebMenu->setEnabled(WFindOnWebMenu::hasEntriesForTrack(*pTrack));
    }
}

void WTrackMenu::loadTrack(
        const TrackPointer& pTrack, const QString& deckGroup) {
    // This asserts that this function is only accessible when a track model is not set,
    // thus maintaining only the TrackPointerList in state and avoiding storing
    // duplicate state with TrackIdList and QModelIndexList.
    VERIFY_OR_DEBUG_ASSERT(!m_pTrackModel) {
        return;
    }

    // Clean all forms of track store
    clearTrackSelection();

    if (!pTrack) {
        return;
    }
    m_pTrack = pTrack;
    m_deckGroup = deckGroup;
}

void WTrackMenu::loadTrackModelIndices(
        const QModelIndexList& trackIndexList) {
    // This asserts that this function is only accessible when a track model is set,
    // thus maintaining only the QModelIndexList in state and avoiding storing
    // duplicate state with TrackIdList and TrackPointerList.
    VERIFY_OR_DEBUG_ASSERT(m_pTrackModel) {
        return;
    }

    // Clean all forms of track store
    clearTrackSelection();

    m_trackIndexList = trackIndexList;
}

TrackIdList WTrackMenu::getTrackIds() const {
    TrackIdList trackIds;
    if (m_pTrackModel) {
        trackIds.reserve(m_trackIndexList.size());
        for (const auto& index : std::as_const(m_trackIndexList)) {
            const auto trackId = m_pTrackModel->getTrackId(index);
            if (!trackId.isValid()) {
                // Skip unavailable tracks
                continue;
            }
            trackIds.push_back(trackId);
        }
    } else {
        if (m_pTrack) {
            const auto trackId = m_pTrack->getId();
            DEBUG_ASSERT(trackId.isValid());
            trackIds.push_back(trackId);
        }
    }
    return trackIds;
}

QList<TrackRef> WTrackMenu::getTrackRefs() const {
    QList<TrackRef> trackRefs;
    if (m_pTrackModel) {
        trackRefs.reserve(m_trackIndexList.size());
        for (const auto& index : std::as_const(m_trackIndexList)) {
            auto trackRef = TrackRef::fromFilePath(
                    m_pTrackModel->getTrackLocation(index),
                    m_pTrackModel->getTrackId(index));
            if (!trackRef.isValid()) {
                // Skip unavailable tracks
                continue;
            }
            trackRefs.push_back(std::move(trackRef));
        }
    } else if (m_pTrack) {
        auto trackRef = TrackRef::fromFileInfo(
                m_pTrack->getFileInfo(),
                m_pTrack->getId());
        trackRefs.push_back(std::move(trackRef));
    }
    return trackRefs;
}

TrackPointer WTrackMenu::getFirstTrackPointer() const {
    if (m_pTrackModel) {
        for (const auto& index : std::as_const(m_trackIndexList)) {
            const auto pTrack = m_pTrackModel->getTrack(index);
            if (pTrack) {
                return pTrack;
            }
            // Skip unavailable tracks
        }
        return TrackPointer();
    }
    return m_pTrack;
}

TrackPointerList WTrackMenu::getTrackPointers() const {
    TrackPointerList tracks;
    if (m_pTrackModel) {
        for (const auto& index : std::as_const(m_trackIndexList)) {
            const auto pTrack = m_pTrackModel->getTrack(index);
            if (pTrack) {
                tracks.append(pTrack);
            }
        }
    } else {
        tracks.append(m_pTrack);
    }
    return tracks;
}

std::unique_ptr<mixxx::TrackPointerIterator> WTrackMenu::newTrackPointerIterator() const {
    if (m_pTrackModel) {
        if (m_trackIndexList.isEmpty()) {
            return nullptr;
        }
        // m_pTrackModel must not be modified during the iteration,
        // neither directly nor indirectly through signals!!!
        return std::make_unique<mixxx::TrackPointerModelIterator>(
                m_pTrackModel,
                m_trackIndexList);
    } else if (m_pTrack) {
        return std::make_unique<mixxx::TrackPointerListIterator>(
                TrackPointerList{m_pTrack});
    }
    return nullptr;
}

int WTrackMenu::applyTrackPointerOperation(
        const QString& progressLabelText,
        const mixxx::TrackPointerOperation* pTrackPointerOperation,
        mixxx::ModalTrackBatchOperationProcessor::Mode operationMode) const {
    const auto pTrackPointerIter = newTrackPointerIterator();
    if (!pTrackPointerIter) {
        // Empty, i.e. nothing to do
        return 0;
    }
    mixxx::ModalTrackBatchOperationProcessor modalOperation(
            pTrackPointerOperation,
            operationMode);
    return modalOperation.processTracks(
            progressLabelText,
            m_pLibrary->trackCollectionManager(),
            pTrackPointerIter.get());
}

const QModelIndexList& WTrackMenu::getTrackIndices() const {
    // Indices are associated with a TrackModel. Can only be obtained
    // if a TrackModel is available.
    DEBUG_ASSERT(m_pTrackModel);
    return m_trackIndexList;
}

void WTrackMenu::slotOpenInFileBrowser() {
    const auto trackRefs = getTrackRefs();
    // Warn when opening many files to prevent system hangs
    constexpr int kMaxFilesToOpenInBrowser = 10;
    if (getTrackCount() > kMaxFilesToOpenInBrowser) {
        QMessageBox::StandardButton reply = QMessageBox::question(
                nullptr,
                tr("Open Many Files in File Browser"),
                tr("You are about to open %n files in the file browser. "
                   "This may slow down or hang your system. "
                   "Are you sure you want to continue?",
                        "",
                        getTrackCount()),
                QMessageBox::Yes | QMessageBox::No,
                QMessageBox::No);

        if (reply != QMessageBox::Yes) {
            return;
        }
    }

    QStringList locations;
    locations.reserve(trackRefs.size());
    for (const auto& trackRef : trackRefs) {
        locations << trackRef.getLocation();
    }
    mixxx::DesktopHelper::openInFileBrowser(locations);
}

void WTrackMenu::slotCrowdRate(int kind) {
    CrowdRatingSession* pSession = CrowdRatingSession::instance();
    if (!pSession || !pSession->isActive()) {
        return;
    }
    pSession->rateTracks(getTrackPointers(), static_cast<CrowdRatingSession::Kind>(kind));
}

void WTrackMenu::slotSelectInLibrary() {
    if (m_pTrack) {
        emit m_pLibrary->selectTrack(m_pTrack->getId());
    }
}

void WTrackMenu::slotFindSimilar() {
    const auto pTrack = getFirstTrackPointer();
    if (!pTrack) {
        return;
    }
    const TrackId seedId = m_pLibrary->similaritySeedFor(*pTrack);
    if (!seedId.isValid()) {
        return;
    }
    m_pLibrary->showSimilarTracks(seedId);
}

namespace {

/// Any deck that is not playing and is not `sourceGroup`. Deliberately never
/// a playing deck - this runs while Andy is live.
QString freeDeckForStemSwap(const QString& sourceGroup) {
    const int numDecks = static_cast<int>(
            ControlObject::get(ConfigKey(kAppGroup, QStringLiteral("num_decks"))));
    for (int i = 0; i < numDecks; ++i) {
        const QString group = PlayerManager::groupForDeck(i);
        if (group == sourceGroup) {
            continue;
        }
        if (ControlObject::get(ConfigKey(group, QStringLiteral("play"))) > 0.0) {
            continue;
        }
        return group;
    }
    return QString();
}

/// Second half of WTrackMenu::slotSwapWithStem(), once the offset is known.
/// May run a moment after the click, so everything is checked again.
/// `inPlace`: the source deck was stopped, so the counterpart replaces its
/// track in that deck (Andy, 2026-10-24) - unless it started playing since.
void finishStemSwap(Library* pLibrary,
        const TrackPointer& pCounterpart,
        const QString& sourceGroup,
        TrackId sourceTrackId,
        double signedOffset,
        bool inPlace) {
    // The source deck must still hold the track the swap was asked for -
    // otherwise the position would be taken from a different song.
    const TrackPointer pSourceNow = PlayerInfo::instance().getTrackInfo(sourceGroup);
    if (!pSourceNow || pSourceNow->getId() != sourceTrackId) {
        qInfo() << "Stem swap dropped: the track in" << sourceGroup
                << "changed while the offset was measured";
        return;
    }
    if (inPlace && ControlObject::get(ConfigKey(sourceGroup, QStringLiteral("play"))) <= 0.0) {
        // Same deck, same position; tempo, pitch, EQ and fader stay.
        pLibrary->loadCounterpartAligned(pCounterpart, sourceGroup, sourceGroup, signedOffset);
        return;
    }
    const QString targetGroup = freeDeckForStemSwap(sourceGroup);
    if (targetGroup.isEmpty()) {
        qInfo() << "Stem swap dropped: no free deck left once the offset was measured";
        return;
    }

    // Safety net (Andy, 2026-09-23): the counterpart starts playing on its own,
    // so its fader goes all the way down *before* the load. It must never be
    // audible until he brings it up himself.
    ControlObject::set(ConfigKey(targetGroup, QStringLiteral("volume")), 0.0);

    // Clone Deck, but for a different file: tempo, pitch and loop state follow
    // the playing deck, and the engine seeks sample-exactly at load time, so
    // the time the load itself takes does not put the new deck behind. The
    // playing deck is never touched.
    pLibrary->loadCounterpartAligned(pCounterpart, targetGroup, sourceGroup, signedOffset);
}

} // namespace

void WTrackMenu::slotSwapWithStem() {
    const auto pTrack = getFirstTrackPointer();
    if (!pTrack || m_deckGroup.isEmpty()) {
        return;
    }
    auto* pTrackCollectionManager = m_pLibrary->trackCollectionManager();
    VERIFY_OR_DEBUG_ASSERT(pTrackCollectionManager) {
        return;
    }

    const bool sourceIsStem =
            mixxx::stemoriginal::isStemFileLocation(pTrack->getLocation());
    const QSqlDatabase database =
            pTrackCollectionManager->internalCollection()->database();
    const TrackId counterpartId = mixxx::stemoriginal::findCounterpartTrackId(
            database,
            *pTrack,
            sourceIsStem ? mixxx::stemoriginal::Counterpart::Original
                         : mixxx::stemoriginal::Counterpart::Stem);
    if (!counterpartId.isValid()) {
        return;
    }
    const TrackPointer pCounterpart =
            pTrackCollectionManager->getTrackById(counterpartId);
    if (!pCounterpart) {
        return;
    }

    // A stopped deck gets the counterpart in place, a playing one is never
    // touched. Refuse up front if there is no free deck, so the answer comes
    // at once rather than after the measurement. The deck is picked again
    // when the measurement is done - it may have started playing meanwhile.
    const bool inPlace =
            ControlObject::get(ConfigKey(m_deckGroup, QStringLiteral("play"))) <= 0.0;
    if (!inPlace && freeDeckForStemSwap(m_deckGroup).isEmpty()) {
        QMessageBox::information(this,
                tr("Swap with Stem Track"),
                tr("No free deck available. Stop or eject a deck first - the "
                   "playing deck is never replaced."));
        return;
    }
    if (s_stemSwapInFlight) {
        return;
    }

    const TrackPointer pOriginal = sourceIsStem ? pCounterpart : pTrack;
    const TrackPointer pStem = sourceIsStem ? pTrack : pCounterpart;
    const auto direction = sourceIsStem
            ? mixxx::stemswap::Direction::StemToOriginal
            : mixxx::stemswap::Direction::OriginalToStem;
    const QString sourceGroup = m_deckGroup;
    const TrackId sourceTrackId = pTrack->getId();
    Library* const pLibrary = m_pLibrary;

    // Measured before for this pair: no need to decode again.
    const auto cached = s_stemSwapOffsetCache.constFind(pStem->getId());
    if (cached != s_stemSwapOffsetCache.constEnd()) {
        finishStemSwap(pLibrary,
                pCounterpart,
                sourceGroup,
                sourceTrackId,
                mixxx::stemswap::signedOffsetSeconds(cached.value(), direction),
                inPlace);
        return;
    }

    // The codec delay between the two files. Measuring decodes the first
    // seconds of both (~0.3 s), which used to freeze the whole UI (Andy,
    // 2026-09-23). It now runs on a worker thread: it only reads the two
    // files and shares nothing with the GUI or the engine, so there is
    // nothing to lock. The load itself follows back on the GUI thread. The
    // wait does not cost alignment - the engine reads the playing deck's
    // position at load time, not at click time. Falls back to no correction
    // if the measurement fails.
    s_stemSwapInFlight = true;
    const TrackId stemId = pStem->getId();
    auto* pWatcher =
            new QFutureWatcher<std::optional<mixxx::stemaudioalign::AudioOffset>>(
                    pLibrary);
    connect(pWatcher,
            &QFutureWatcherBase::finished,
            pLibrary,
            [pWatcher,
                    pLibrary,
                    pCounterpart,
                    sourceGroup,
                    sourceTrackId,
                    stemId,
                    direction,
                    inPlace]() {
                s_stemSwapInFlight = false;
                const std::optional<mixxx::stemaudioalign::AudioOffset> offset =
                        pWatcher->result();
                pWatcher->deleteLater();
                if (offset) {
                    s_stemSwapOffsetCache.insert(stemId, offset->seconds);
                }
                finishStemSwap(pLibrary,
                        pCounterpart,
                        sourceGroup,
                        sourceTrackId,
                        mixxx::stemswap::signedOffsetSeconds(
                                offset ? offset->seconds : 0.0, direction),
                        inPlace);
            });
    pWatcher->setFuture(QtConcurrent::run([pOriginal, pStem]() {
        return mixxx::stemaudioalign::measureTrackOffset(pOriginal, pStem);
    }));
}

namespace {

class ImportMetadataFromFileTagsTrackPointerOperation : public mixxx::TrackPointerOperation {
  public:
    explicit ImportMetadataFromFileTagsTrackPointerOperation(
            const UserSettings& userSettings)
            : m_params(SyncTrackMetadataParams::readFromUserSettings(userSettings)) {
    }

  private:
    void doApply(
            const TrackPointer& pTrack) const override {
        // The user has explicitly requested to reload metadata from the file
        // to override the information within Mixxx! Custom cover art must be
        // reloaded separately.
        SoundSourceProxy(pTrack).updateTrackFromSource(
                SoundSourceProxy::UpdateTrackFromSourceMode::Always,
                m_params);
    }

    const SyncTrackMetadataParams m_params;
};

} // anonymous namespace

void WTrackMenu::slotUpdateReplayGainFromPregain() {
    VERIFY_OR_DEBUG_ASSERT(m_pTrack) {
        return;
    }
    VERIFY_OR_DEBUG_ASSERT(!m_deckGroup.isEmpty()) {
        return;
    }

    const double gain = ControlObject::get(ConfigKey(m_deckGroup, "pregain"));
    // Gain is at unity already, ignore and return.
    if (gain == 1.0) {
        return;
    }
    m_pTrack->adjustReplayGainFromPregain(gain, m_deckGroup);
}

void WTrackMenu::slotTranslateBeatsHalf() {
    VERIFY_OR_DEBUG_ASSERT(m_pTrack) {
        return;
    }
    const mixxx::BeatsPointer pBeats = m_pTrack->getBeats();
    if (!pBeats) {
        return;
    }
    const auto translatedBeats = pBeats->tryTranslateBeats(0.5);
    if (!translatedBeats) {
        return;
    }
    m_pTrack->trySetBeats(*translatedBeats);
}

void WTrackMenu::slotImportMetadataFromFileTags() {
    const auto progressLabelText =
            tr("Importing metadata of %n track(s) from file tags", "", getTrackCount());
    const auto trackOperator =
            ImportMetadataFromFileTagsTrackPointerOperation(*m_pConfig);
    applyTrackPointerOperation(
            progressLabelText,
            &trackOperator,
            // Update the database to reflect the recent changes. This is
            // crucial for additional metadata like custom tags that are
            // directly fetched from the database for certain use cases!
            mixxx::ModalTrackBatchOperationProcessor::Mode::ApplyAndSave);
}

namespace {

/// Copies the DJ state of a stem track's non-stem original onto the stem
/// track. The originals are resolved up front (they need database queries and
/// a confirmation dialog), so the operation only has to look them up by the
/// stem file's location.
/// What the import did to the cue positions, collected across the selection so
/// that it can be reported once at the end.
/// Running min/max of a set of shifts.
struct ShiftRange {
    int count = 0;
    double minMillis = 0.0;
    double maxMillis = 0.0;

    void add(double millis) {
        minMillis = count == 0 ? millis : std::min(minMillis, millis);
        maxMillis = count == 0 ? millis : std::max(maxMillis, millis);
        count++;
    }

    QString toString() const {
        return qFuzzyCompare(minMillis + 1.0, maxMillis + 1.0)
                ? QObject::tr("%1 ms").arg(minMillis, 0, 'f', 1)
                : QObject::tr("%1 to %2 ms")
                          .arg(minMillis, 0, 'f', 1)
                          .arg(maxMillis, 0, 'f', 1);
    }
};

struct ImportFromOriginalSummary {
    /// Stem tracks whose cues and grid were moved by the offset measured in
    /// the audio.
    ShiftRange audioAligned;
    /// Of those, the ones whose offset is outside the usual codec delay band.
    /// Still applied - the audio is the measurement - but worth a look.
    QStringList unusualAudioShiftTracks;
    int alignedCount = 0;
    double minShiftMillis = 0.0;
    double maxShiftMillis = 0.0;
    /// Stem tracks that kept their own beat grid but took over the original's
    /// tempo.
    int bpmAdoptedCount = 0;
    /// Stem tracks without a usable beat grid of their own: their cues could
    /// not be corrected for the stem file's codec delay.
    QStringList unalignedTracks;
    /// Stem tracks whose correction was negative or far larger than a codec
    /// delay can be - a strong hint that their beat grid is wrong. Each entry
    /// carries the offending shift so it can be reported without a lookup.
    QStringList implausibleShiftTracks;
    /// B2: stem tracks that now show their original's cover.
    int coversCopied = 0;
};

class ImportFromOriginalTrackPointerOperation : public mixxx::TrackPointerOperation {
  public:
    ImportFromOriginalTrackPointerOperation(
            QHash<QString, TrackPointer> originalsByStemLocation,
            std::shared_ptr<ImportFromOriginalSummary> pSummary,
            QString coverDirectory)
            : m_originalsByStemLocation(std::move(originalsByStemLocation)),
              m_pSummary(std::move(pSummary)),
              m_coverDirectory(std::move(coverDirectory)) {
    }

  private:
    void doApply(
            const TrackPointer& pTrack) const override {
        VERIFY_OR_DEBUG_ASSERT(pTrack) {
            return;
        }
        const auto it = m_originalsByStemLocation.constFind(pTrack->getLocation());
        if (it == m_originalsByStemLocation.constEnd() || !it.value()) {
            // Not a stem track, or no original was found for it.
            return;
        }
        // Decoding both files takes a moment per track, which is what the
        // progress dialog is for.
        const std::optional<mixxx::stemaudioalign::AudioOffset> audioOffset =
                mixxx::stemaudioalign::measureTrackOffset(it.value(), pTrack);
        const mixxx::stemoriginal::ImportResult result =
                mixxx::stemoriginal::importFromOriginal(*pTrack,
                        *it.value(),
                        audioOffset ? std::optional<double>(audioOffset->seconds)
                                    : std::nullopt);
        // B2: the cover comes along too (Mixxx only, never into the file).
        const auto coverResult = mixxx::stemoriginal::copyCoverFromOriginal(
                *pTrack, *it.value(), m_coverDirectory);
        if (!m_pSummary) {
            return;
        }
        if (coverResult == mixxx::stemoriginal::CoverCopyResult::Copied) {
            m_pSummary->coversCopied++;
        }
        if (result.alignedToAudio) {
            m_pSummary->audioAligned.add(result.alignmentShiftMillis);
            if (mixxx::stemoriginal::isImplausibleAlignmentShift(
                        result.alignmentShiftMillis)) {
                m_pSummary->unusualAudioShiftTracks.append(
                        QStringLiteral("%1  (%2 ms)")
                                .arg(pTrack->getInfo())
                                .arg(result.alignmentShiftMillis, 0, 'f', 1));
            }
        } else if (result.alignedToTargetGrid) {
            if (m_pSummary->alignedCount == 0) {
                m_pSummary->minShiftMillis = result.alignmentShiftMillis;
                m_pSummary->maxShiftMillis = result.alignmentShiftMillis;
            } else {
                m_pSummary->minShiftMillis = std::min(
                        m_pSummary->minShiftMillis, result.alignmentShiftMillis);
                m_pSummary->maxShiftMillis = std::max(
                        m_pSummary->maxShiftMillis, result.alignmentShiftMillis);
            }
            m_pSummary->alignedCount++;
            if (result.bpmAdopted > 0) {
                m_pSummary->bpmAdoptedCount++;
            }
            if (mixxx::stemoriginal::isImplausibleAlignmentShift(
                        result.alignmentShiftMillis)) {
                m_pSummary->implausibleShiftTracks.append(
                        QStringLiteral("%1  (%2 ms)")
                                .arg(pTrack->getInfo())
                                .arg(result.alignmentShiftMillis, 0, 'f', 1));
            }
        } else {
            m_pSummary->unalignedTracks.append(pTrack->getInfo());
        }
    }

    const QHash<QString, TrackPointer> m_originalsByStemLocation;
    const std::shared_ptr<ImportFromOriginalSummary> m_pSummary;
    const QString m_coverDirectory;
};

/// B2: what "Copy Cover From Original Track" did, reported once at the end.
struct CopyCoverSummary {
    int copied = 0;
    int unchanged = 0;
    QStringList noCoverOnOriginal;
    QStringList failed;
};

/// B2: only the cover of the original, nothing else - safe to run on the whole
/// stem library to backfill stems that were imported before CP172.
class CopyCoverFromOriginalTrackPointerOperation : public mixxx::TrackPointerOperation {
  public:
    CopyCoverFromOriginalTrackPointerOperation(
            QHash<QString, TrackPointer> originalsByStemLocation,
            std::shared_ptr<CopyCoverSummary> pSummary,
            QString coverDirectory)
            : m_originalsByStemLocation(std::move(originalsByStemLocation)),
              m_pSummary(std::move(pSummary)),
              m_coverDirectory(std::move(coverDirectory)) {
    }

  private:
    void doApply(
            const TrackPointer& pTrack) const override {
        VERIFY_OR_DEBUG_ASSERT(pTrack) {
            return;
        }
        const auto it = m_originalsByStemLocation.constFind(pTrack->getLocation());
        if (it == m_originalsByStemLocation.constEnd() || !it.value()) {
            return;
        }
        const auto result = mixxx::stemoriginal::copyCoverFromOriginal(
                *pTrack, *it.value(), m_coverDirectory);
        switch (result) {
        case mixxx::stemoriginal::CoverCopyResult::Copied:
            m_pSummary->copied++;
            break;
        case mixxx::stemoriginal::CoverCopyResult::Unchanged:
            m_pSummary->unchanged++;
            break;
        case mixxx::stemoriginal::CoverCopyResult::NoCoverOnSource:
            m_pSummary->noCoverOnOriginal.append(pTrack->getInfo());
            break;
        case mixxx::stemoriginal::CoverCopyResult::Failed:
            m_pSummary->failed.append(pTrack->getInfo());
            break;
        }
    }

    const QHash<QString, TrackPointer> m_originalsByStemLocation;
    const std::shared_ptr<CopyCoverSummary> m_pSummary;
    const QString m_coverDirectory;
};

/// Joins at most `maxCount` track descriptions into a bullet list for a
/// message box.
QString formatTrackList(const QStringList& trackInfos, int maxCount = 10) {
    QStringList lines;
    for (const auto& trackInfo : trackInfos) {
        if (lines.size() >= maxCount) {
            lines.append(QObject::tr("... and %n more", "", trackInfos.size() - maxCount));
            break;
        }
        lines.append(QStringLiteral("\xE2\x80\xA2 ") + trackInfo);
    }
    return lines.join(QChar('\n'));
}

} // anonymous namespace

void WTrackMenu::slotImportFromOriginalTrack() {
    auto* pTrackCollectionManager = m_pLibrary->trackCollectionManager();
    VERIFY_OR_DEBUG_ASSERT(pTrackCollectionManager) {
        return;
    }
    const QSqlDatabase database =
            pTrackCollectionManager->internalCollection()->database();

    QHash<QString, TrackPointer> originalsByStemLocation;
    QStringList missingOriginals;
    QStringList overwrittenTracks;
    const TrackPointerList trackPointers = getTrackPointers();
    for (const auto& pTrack : trackPointers) {
        if (!pTrack) {
            continue;
        }
        const QString location = pTrack->getLocation();
        if (!mixxx::stemoriginal::isStemFileLocation(location)) {
            // Silently skipped: a mixed selection is a normal way to use this.
            continue;
        }
        const TrackId originalTrackId =
                mixxx::stemoriginal::findOriginalTrackId(database, *pTrack);
        TrackPointer pOriginalTrack;
        if (originalTrackId.isValid()) {
            pOriginalTrack = pTrackCollectionManager->getTrackById(originalTrackId);
        }
        if (!pOriginalTrack) {
            missingOriginals.append(pTrack->getInfo());
            continue;
        }
        if (mixxx::stemoriginal::hasUserCueData(*pTrack)) {
            overwrittenTracks.append(pTrack->getInfo());
        }
        originalsByStemLocation.insert(location, pOriginalTrack);
    }

    if (originalsByStemLocation.isEmpty()) {
        QMessageBox::information(this,
                tr("Import From Original Track"),
                missingOriginals.isEmpty()
                        ? tr("No stem tracks are selected.")
                        : tr("No matching non-stem track was found in the "
                             "library for:") +
                                QStringLiteral("\n\n") +
                                formatTrackList(missingOriginals));
        return;
    }

    // Safety net: never silently destroy cue work that was done on the stem
    // track itself.
    if (!overwrittenTracks.isEmpty()) {
        QMessageBox msgBox(this);
        msgBox.setIcon(QMessageBox::Warning);
        msgBox.setWindowTitle(tr("Import From Original Track"));
        msgBox.setText(tr("%n of the selected stem track(s) already have hot "
                          "cues or loops.",
                "",
                overwrittenTracks.size()));
        msgBox.setInformativeText(
                tr("Importing from the original track will replace them, "
                   "together with the beat grid, key and tags.") +
                QStringLiteral("\n\n") + formatTrackList(overwrittenTracks));
        QPushButton* pOverwriteButton =
                msgBox.addButton(tr("Overwrite"), QMessageBox::AcceptRole);
        msgBox.addButton(QMessageBox::Cancel);
        msgBox.setDefaultButton(QMessageBox::Cancel);
        msgBox.exec();
        if (msgBox.clickedButton() != pOverwriteButton) {
            return;
        }
    }

    const auto progressLabelText =
            tr("Importing %n stem track(s) from their original track",
                    "",
                    originalsByStemLocation.size());
    const auto pSummary = std::make_shared<ImportFromOriginalSummary>();
    const auto trackOperator =
            ImportFromOriginalTrackPointerOperation(originalsByStemLocation,
                    pSummary,
                    mixxx::stemoriginal::stemCoverDirectory(
                            m_pConfig->getSettingsPath()));
    applyTrackPointerOperation(
            progressLabelText,
            &trackOperator,
            // Write the imported cues/beats/metadata to the database right
            // away instead of waiting for the tracks to be evicted from the
            // cache.
            mixxx::ModalTrackBatchOperationProcessor::Mode::ApplyAndSave);

    QStringList report;
    if (pSummary->audioAligned.count > 0) {
        report.append(tr("%n track(s): cue positions and beat grid were taken "
                         "from the original and moved by %1, measured by "
                         "comparing the audio of both files.",
                "",
                pSummary->audioAligned.count)
                              .arg(pSummary->audioAligned.toString()));
    }
    if (!pSummary->unusualAudioShiftTracks.isEmpty()) {
        report.append(tr("%n track(s) have an unusual offset between stem and "
                         "original. It was measured from the audio and has "
                         "been applied, but check them on a deck:",
                              "",
                              pSummary->unusualAudioShiftTracks.size()) +
                QStringLiteral("\n") +
                formatTrackList(pSummary->unusualAudioShiftTracks));
    }
    if (pSummary->alignedCount > 0) {
        const QString shiftText = qFuzzyCompare(
                                          pSummary->minShiftMillis + 1.0,
                                          pSummary->maxShiftMillis + 1.0)
                ? tr("%1 ms").arg(pSummary->minShiftMillis, 0, 'f', 1)
                : tr("%1 to %2 ms")
                          .arg(pSummary->minShiftMillis, 0, 'f', 1)
                          .arg(pSummary->maxShiftMillis, 0, 'f', 1);
        report.append(tr("%n track(s): the audio could not be compared, so cue "
                         "positions were corrected by %1 to match the stem "
                         "file's own beat grid.",
                "",
                pSummary->alignedCount)
                              .arg(shiftText));
    }
    if (!pSummary->implausibleShiftTracks.isEmpty()) {
        report.append(
                tr("CHECK THE BEAT GRID of %n track(s). Their cue positions "
                   "needed a correction that a stem file's codec delay cannot "
                   "produce: that delay only ever pushes the stem's audio "
                   "later, by roughly %1 to %2 ms. A negative correction, or "
                   "one well past that, means the two beat grids were matched "
                   "on the wrong beat or the stem's grid is off. Fix the grid "
                   "and import again:",
                        "",
                        pSummary->implausibleShiftTracks.size())
                        .arg(mixxx::stemoriginal::kMinPlausibleShiftMillis, 0, 'f', 0)
                        .arg(mixxx::stemoriginal::kMaxPlausibleShiftMillis, 0, 'f', 0) +
                QStringLiteral("\n") +
                formatTrackList(pSummary->implausibleShiftTracks));
    }
    if (pSummary->bpmAdoptedCount > 0) {
        report.append(tr("%n track(s): the beat grid keeps the stem file's own "
                         "beat positions and now runs at the original track's "
                         "BPM.",
                "",
                pSummary->bpmAdoptedCount));
    }
    if (!pSummary->unalignedTracks.isEmpty()) {
        report.append(tr("%n track(s) have no beat grid of their own, so their "
                         "cue positions could not be corrected and will be a "
                         "few tens of milliseconds early. Analyze them and "
                         "import again:",
                              "",
                              pSummary->unalignedTracks.size()) +
                QStringLiteral("\n") + formatTrackList(pSummary->unalignedTracks));
    }
    if (pSummary->coversCopied > 0) {
        report.append(tr("%n track(s) now show the cover of their original.",
                "",
                pSummary->coversCopied));
    }
    if (!missingOriginals.isEmpty()) {
        report.append(
                tr("No matching non-stem track was found in the library for:") +
                QStringLiteral("\n") + formatTrackList(missingOriginals));
    }
    if (!report.isEmpty()) {
        QMessageBox::information(this,
                tr("Import From Original Track"),
                report.join(QStringLiteral("\n\n")));
    }
}

void WTrackMenu::slotCopyCoverFromOriginalTrack() {
    auto* pTrackCollectionManager = m_pLibrary->trackCollectionManager();
    VERIFY_OR_DEBUG_ASSERT(pTrackCollectionManager) {
        return;
    }
    const QSqlDatabase database =
            pTrackCollectionManager->internalCollection()->database();

    QHash<QString, TrackPointer> originalsByStemLocation;
    QStringList missingOriginals;
    const TrackPointerList trackPointers = getTrackPointers();
    for (const auto& pTrack : trackPointers) {
        if (!pTrack) {
            continue;
        }
        const QString location = pTrack->getLocation();
        if (!mixxx::stemoriginal::isStemFileLocation(location)) {
            continue;
        }
        const TrackId originalTrackId =
                mixxx::stemoriginal::findOriginalTrackId(database, *pTrack);
        TrackPointer pOriginalTrack;
        if (originalTrackId.isValid()) {
            pOriginalTrack = pTrackCollectionManager->getTrackById(originalTrackId);
        }
        if (!pOriginalTrack) {
            missingOriginals.append(pTrack->getInfo());
            continue;
        }
        originalsByStemLocation.insert(location, pOriginalTrack);
    }

    const QString title = tr("Copy Cover From Original Track");
    if (originalsByStemLocation.isEmpty()) {
        QMessageBox::information(this,
                title,
                missingOriginals.isEmpty()
                        ? tr("No stem tracks are selected.")
                        : tr("No matching non-stem track was found in the "
                             "library for:") +
                                QStringLiteral("\n\n") +
                                formatTrackList(missingOriginals));
        return;
    }

    const auto pSummary = std::make_shared<CopyCoverSummary>();
    const auto trackOperator = CopyCoverFromOriginalTrackPointerOperation(
            originalsByStemLocation,
            pSummary,
            mixxx::stemoriginal::stemCoverDirectory(m_pConfig->getSettingsPath()));
    applyTrackPointerOperation(
            tr("Copying the cover of %n stem track(s) from their original",
                    "",
                    originalsByStemLocation.size()),
            &trackOperator,
            mixxx::ModalTrackBatchOperationProcessor::Mode::ApplyAndSave);

    QStringList report;
    report.append(tr("%n stem track(s) now show the cover of their original.",
            "",
            pSummary->copied));
    if (pSummary->unchanged > 0) {
        report.append(tr("%n already had it.", "", pSummary->unchanged));
    }
    if (!pSummary->noCoverOnOriginal.isEmpty()) {
        report.append(tr("The original of %n track(s) has no cover:",
                              "",
                              pSummary->noCoverOnOriginal.size()) +
                QStringLiteral("\n") +
                formatTrackList(pSummary->noCoverOnOriginal));
    }
    if (!pSummary->failed.isEmpty()) {
        report.append(tr("The cover of %n track(s) could not be read or stored:",
                              "",
                              pSummary->failed.size()) +
                QStringLiteral("\n") + formatTrackList(pSummary->failed));
    }
    if (!missingOriginals.isEmpty()) {
        report.append(
                tr("No matching non-stem track was found in the library for:") +
                QStringLiteral("\n") + formatTrackList(missingOriginals));
    }
    QMessageBox::information(this, title, report.join(QStringLiteral("\n\n")));
}

namespace {

class ExportMetadataIntoFileTagsTrackPointerOperation : public mixxx::TrackPointerOperation {
  private:
    void doApply(
            const TrackPointer& pTrack) const override {
        pTrack->markForMetadataExport();
    }
};

} // anonymous namespace

void WTrackMenu::slotExportMetadataIntoFileTags() {
    // Export of metadata is deferred until all references to the
    // corresponding track object have been dropped. Otherwise
    // writing to files that are still used for playback might
    // cause crashes or at least audible glitches!
    mixxx::DlgTrackMetadataExport::showMessageBoxOncePerSession();

    const auto progressLabelText =
            tr("Marking metadata of %n track(s) to be exported into file tags",
                    "",
                    getTrackCount());
    const auto trackOperator =
            ExportMetadataIntoFileTagsTrackPointerOperation();
    applyTrackPointerOperation(
            progressLabelText,
            &trackOperator);
}

void WTrackMenu::slotUpdateExternalTrackCollection(
        ExternalTrackCollection* externalTrackCollection) {
    VERIFY_OR_DEBUG_ASSERT(externalTrackCollection) {
        return;
    }

    externalTrackCollection->updateTracks(getTrackRefs());
}

void WTrackMenu::slotPopulatePlaylistMenu() {
    // The user may open the Playlist submenu, move their cursor away, then
    // return to the Playlist submenu before exiting the track context menu.
    // Avoid querying the database multiple times in that case.
    if (m_bPlaylistMenuLoaded) {
        return;
    }
    m_pPlaylistMenu->clear();
    const PlaylistDAO& playlistDao = m_pLibrary->trackCollectionManager()
                                             ->internalCollection()
                                             ->getPlaylistDAO();
    const QList<QPair<int, QString>> playlists =
            playlistDao.getPlaylists(PlaylistDAO::PLHT_NOT_HIDDEN);

    // Show only the first page until the user asks for all of them, so a large
    // collection cannot produce a submenu taller than the screen.
    const int shownCount = m_bPlaylistMenuShowAll
            ? playlists.size()
            : std::min<int>(playlists.size(), kPlaylistMenuPageSize);

    const QList<QPair<int, QString>> shownPlaylists = playlists.mid(0, shownCount);
    for (const auto& [id, name] : shownPlaylists) {
        // No leak because making the menu the parent means they will be
        // auto-deleted
        int plId = id;
        auto pAction = make_parented<QAction>(
                mixxx::escapeTextPropertyWithoutShortcuts(name),
                m_pPlaylistMenu);
        bool locked = playlistDao.isPlaylistLocked(plId);
        pAction->setEnabled(!locked);
        m_pPlaylistMenu->addAction(pAction);
        connect(pAction,
                &QAction::triggered,
                this,
                [this, plId] {
                    addSelectionToPlaylist(plId);
                });
    }
    m_pPlaylistMenu->addSeparator();
    if (shownCount < playlists.size()) {
        auto showAllAction = make_parented<QAction>(
                tr("Show All Playlists (%1 more)…")
                        .arg(playlists.size() - shownCount),
                m_pPlaylistMenu);
        m_pPlaylistMenu->addAction(showAllAction);
        // Rebuild the submenu in place, now without the limit. Triggering an
        // action closes the whole track menu, so the rebuild is queued: it has
        // to happen after Qt is done tearing the menu down, otherwise we would
        // be deleting the actions that are still being handled.
        connect(showAllAction, &QAction::triggered, this, [this] {
            m_bPlaylistMenuShowAll = true;
            m_bPlaylistMenuLoaded = false;
            QMetaObject::invokeMethod(
                    this,
                    [this] {
                        slotPopulatePlaylistMenu();
                        m_pPlaylistMenu->exec(QCursor::pos());
                    },
                    Qt::QueuedConnection);
        });
    }
    auto newPlaylistAction = make_parented<QAction>(tr("Create New Playlist"), m_pPlaylistMenu);
    m_pPlaylistMenu->addAction(newPlaylistAction);
    connect(newPlaylistAction, &QAction::triggered, this, [this] { addSelectionToPlaylist(-1); });
    m_bPlaylistMenuLoaded = true;
}

void WTrackMenu::addSelectionToPlaylist(int iPlaylistId) {
    const TrackIdList trackIds = getTrackIds();
    if (trackIds.isEmpty()) {
        qWarning() << "No tracks selected for playlist";
        return;
    }

    PlaylistDAO& playlistDao = m_pLibrary->trackCollectionManager()
                                       ->internalCollection()
                                       ->getPlaylistDAO();

    if (iPlaylistId == -1) { // i.e. a new playlist is suppose to be created
        QString name;
        bool validNameGiven = false;

        do {
            bool ok = false;
            name = QInputDialog::getText(nullptr,
                    tr("Create New Playlist"),
                    tr("Enter name for new playlist:"),
                    QLineEdit::Normal,
                    tr("New Playlist"),
                    &ok)
                           .trimmed();
            if (!ok) {
                return;
            }
            if (playlistDao.getPlaylistIdFromName(name) != -1) {
                QMessageBox::warning(nullptr,
                        tr("Playlist Creation Failed"),
                        tr("A playlist by that name already exists."));
            } else if (name.isEmpty()) {
                QMessageBox::warning(nullptr,
                        tr("Playlist Creation Failed"),
                        tr("A playlist cannot have a blank name."));
            } else {
                validNameGiven = true;
            }
        } while (!validNameGiven);
        iPlaylistId = playlistDao.createPlaylist(name); //-1 is changed to the new playlist ID return from the DAO
        if (iPlaylistId == -1) {
            QMessageBox::warning(nullptr,
                    tr("Playlist Creation Failed"),
                    tr("An unknown error occurred while creating playlist: ") + name);
            return;
        }
    }

    // TODO(XXX): Care whether the append succeeded.
    m_pLibrary->trackCollectionManager()->unhideTracks(trackIds);
    playlistDao.appendTracksToPlaylist(trackIds, iPlaylistId);
}

void WTrackMenu::slotPopulateCrateMenu() {
    // The user may open the Crate submenu, move their cursor away, then
    // return to the Crate submenu before exiting the track context menu.
    // Avoid querying the database multiple times in that case.
    if (m_bCrateMenuLoaded) {
        return;
    }
    m_pCrateMenu->clear();
    const TrackIdList trackIds = getTrackIds();

    CrateSummarySelectResult allCrates(
            m_pLibrary->trackCollectionManager()
                    ->internalCollection()
                    ->crates()
                    .selectCratesWithTrackCount(trackIds));

    CrateSummary crate;
    while (allCrates.populateNext(&crate)) {
        auto pAction = make_parented<QWidgetAction>(
                m_pCrateMenu);
        // Use a custom QCheckBox with fixed hover behavior.
        auto pCheckBox = make_parented<WMenuCheckBox>(
                mixxx::escapeTextPropertyWithoutShortcuts(crate.getName()),
                m_pCrateMenu);
        pCheckBox->setProperty("crateId", QVariant::fromValue(crate.getId()));
        pCheckBox->setEnabled(!crate.isLocked());
        // Strangely, the normal styling of QActions does not automatically
        // apply to QWidgetActions. The :selected pseudo-state unfortunately
        // does not work with QWidgetAction. :hover works for selecting items
        // with the mouse, but not with the keyboard. :focus works for the
        // keyboard but with the mouse, the last clicked item keeps the style
        // after the mouse cursor is moved to hover over another item.

        // ronso0 Disabling this stylesheet allows to override the OS style
        // of the :hover and :focus state.
        //        pCheckBox->setStyleSheet(
        //            QString("QCheckBox {color: %1;}").arg(
        //                    pCheckBox->palette().text().color().name()) + "\n" +
        //            QString("QCheckBox:hover {background-color: %1;}").arg(
        //                    pCheckBox->palette().highlight().color().name()));
        pAction->setEnabled(!crate.isLocked());
        pAction->setDefaultWidget(pCheckBox.get());

        if (crate.getTrackCount() == 0) {
            pCheckBox->setChecked(false);
        } else if (crate.getTrackCount() == (uint)trackIds.length()) {
            pCheckBox->setChecked(true);
        } else {
            pCheckBox->setTristate(true);
            pCheckBox->setCheckState(Qt::PartiallyChecked);
        }

        m_pCrateMenu->addAction(pAction.get());
        connect(pAction.get(), &QAction::triggered, this, [this, pCheckBox{pCheckBox.get()}] { updateSelectionCrates(pCheckBox); });

#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0)
        connect(pCheckBox.get(),
                &QCheckBox::checkStateChanged,
                this,
                [this, pCheckBox{pCheckBox.get()}] {
                    updateSelectionCrates(pCheckBox);
                });
#else
        connect(pCheckBox.get(), &QCheckBox::stateChanged, this, [this, pCheckBox{pCheckBox.get()}] { updateSelectionCrates(pCheckBox); });
#endif
    }
    m_pCrateMenu->addSeparator();
    auto newCrateAction = make_parented<QAction>(tr("Add to New Crate"), m_pCrateMenu);
    m_pCrateMenu->addAction(newCrateAction);
    connect(newCrateAction, &QAction::triggered, this, &WTrackMenu::addSelectionToNewCrate);
    m_bCrateMenuLoaded = true;
}

void WTrackMenu::updateSelectionCrates(QWidget* pWidget) {
    auto* pCheckBox = qobject_cast<QCheckBox*>(pWidget);
    VERIFY_OR_DEBUG_ASSERT(pCheckBox) {
        qWarning() << "crateId is not of CrateId type";
        return;
    }
    CrateId crateId = pCheckBox->property("crateId").value<CrateId>();

    const TrackIdList trackIds = getTrackIds();

    if (trackIds.isEmpty()) {
        qWarning() << "No tracks selected for crate";
        return;
    }

    // we need to disable tristate again as the mixed state will now be gone and can't be brought back
    pCheckBox->setTristate(false);
    if (!pCheckBox->isChecked()) {
        if (crateId.isValid()) {
            m_pLibrary->trackCollectionManager()
                    ->internalCollection()
                    ->removeCrateTracks(crateId, trackIds);
        }
    } else {
        if (!crateId.isValid()) { // i.e. a new crate is suppose to be created
            crateId = CrateFeatureHelper(
                    m_pLibrary->trackCollectionManager()->internalCollection(), m_pConfig)
                              .createEmptyCrate();
        }
        if (crateId.isValid()) {
            m_pLibrary->trackCollectionManager()->unhideTracks(trackIds);
            m_pLibrary->trackCollectionManager()
                    ->internalCollection()
                    ->addCrateTracks(crateId, trackIds);
        }
    }
}

void WTrackMenu::addSelectionToNewCrate() {
    const TrackIdList trackIds = getTrackIds();

    if (trackIds.isEmpty()) {
        qWarning() << "No tracks selected for crate";
        return;
    }

    CrateId crateId = CrateFeatureHelper(
            m_pLibrary->trackCollectionManager()->internalCollection(), m_pConfig)
                              .createEmptyCrate();

    if (crateId.isValid()) {
        m_pLibrary->trackCollectionManager()->unhideTracks(trackIds);
        m_pLibrary->trackCollectionManager()
                ->internalCollection()
                ->addCrateTracks(crateId, trackIds);
    }
}

void WTrackMenu::addToAnalysis(AnalyzerTrack::Options options) {
    const TrackIdList trackIds = getTrackIds();
    if (trackIds.empty()) {
        qWarning() << "No tracks selected for analysis";
        return;
    }

    QList<AnalyzerScheduledTrack> tracks;
    for (auto trackId : trackIds) {
        AnalyzerScheduledTrack track(trackId, options);
        tracks.append(track);
    }

    emit m_pLibrary->analyzeTracks(tracks);
}

void WTrackMenu::slotAnalyze() {
    addToAnalysis();
}

void WTrackMenu::slotReanalyze() {
    clearBeats();
    addToAnalysis();
}

void WTrackMenu::slotReanalyzeWithFixedTempo() {
    clearBeats();
    AnalyzerTrack::Options options;
    options.useFixedTempo = true;
    addToAnalysis(options);
}

void WTrackMenu::slotReanalyzeWithVariableTempo() {
    clearBeats();
    AnalyzerTrack::Options options;
    options.useFixedTempo = false;
    addToAnalysis(options);
}

void WTrackMenu::slotLockBpm() {
    lockBpm(true);
}

void WTrackMenu::slotApproveBpm() {
    if (m_pLibrary) {
        m_pLibrary->approveBpm(getTrackPointers(), true, parentWidget() ? parentWidget() : this);
    }
}

void WTrackMenu::slotRemoveBpmApproval() {
    if (m_pLibrary) {
        m_pLibrary->approveBpm(getTrackPointers(), false, parentWidget() ? parentWidget() : this);
    }
}

void WTrackMenu::slotToggleNoOnes() {
    // andy-custom IDEA-29 step 3: QAction already flipped its check state =
    // the target for every selected track.
    const bool noOnes = m_pNoOnesAction->isChecked();
    const auto trackPointers = getTrackPointers();
    for (const TrackPointer& pTrack : trackPointers) {
        mixxx::bargrid::setNoOnes(pTrack, noOnes);
    }
}

void WTrackMenu::slotApproveGrid() {
    if (m_pLibrary) {
        m_pLibrary->approveGrid(getTrackPointers(), true, parentWidget() ? parentWidget() : this);
    }
}

void WTrackMenu::slotRemoveGridApproval() {
    if (m_pLibrary) {
        m_pLibrary->approveGrid(getTrackPointers(), false, parentWidget() ? parentWidget() : this);
    }
}

void WTrackMenu::slotUnlockBpm() {
    lockBpm(false);
}

namespace {

class ScaleBpmTrackPointerOperation : public mixxx::TrackPointerOperation {
  public:
    explicit ScaleBpmTrackPointerOperation(mixxx::Beats::BpmScale bpmScale)
            : m_bpmScale(bpmScale) {
    }

  private:
    void doApply(
            const TrackPointer& pTrack) const override {
        if (pTrack->isBpmLocked()) {
            return;
        }
        const mixxx::BeatsPointer pBeats = pTrack->getBeats();
        if (!pBeats) {
            return;
        }
        const auto scaledBeats = pBeats->tryScale(m_bpmScale);
        if (!scaledBeats) {
            return;
        }
        pTrack->trySetBeats(*scaledBeats);
    }

    const mixxx::Beats::BpmScale m_bpmScale;
};

} // anonymous namespace

void WTrackMenu::slotScaleBpm(mixxx::Beats::BpmScale scale) {
    const auto progressLabelText =
            tr("Scaling BPM of %n track(s)", "", getTrackCount());
    const auto trackOperator =
            ScaleBpmTrackPointerOperation(scale);
    applyTrackPointerOperation(
            progressLabelText,
            &trackOperator);
}

namespace {

class UndoBeatsChangeTrackPointerOperation : public mixxx::TrackPointerOperation {
  public:
    explicit UndoBeatsChangeTrackPointerOperation() {
    }

  private:
    void doApply(
            const TrackPointer& pTrack) const override {
        if (pTrack->isBpmLocked()) {
            return;
        }
        pTrack->undoBeatsChange();
    }
};

} // anonymous namespace

void WTrackMenu::slotUndoBeatsChange() {
    const auto progressLabelText =
            tr("Undo BPM/beats change of %n track(s)", "", getTrackCount());
    const auto trackOperator =
            UndoBeatsChangeTrackPointerOperation();
    applyTrackPointerOperation(
            progressLabelText,
            &trackOperator);
}

bool WTrackMenu::canUndoBeatsChange() const {
    const auto pTrackPointerIterator = newTrackPointerIterator();
    if (!pTrackPointerIterator) {
        // Empty, i.e. nothing to do
        return false;
    }
    while (auto nextTrackPointer = pTrackPointerIterator->nextItem()) {
        const auto pTrack = *nextTrackPointer;
        if (!pTrack->canUndoBeatsChange()) {
            return false;
        }
    }
    return true;
}

namespace {

class LockBpmTrackPointerOperation : public mixxx::TrackPointerOperation {
  public:
    explicit LockBpmTrackPointerOperation(bool lock)
            : m_lock(lock) {
    }

  private:
    void doApply(
            const TrackPointer& pTrack) const override {
        pTrack->setBpmLocked(m_lock);
    }

    const bool m_lock;
};

} // anonymous namespace

void WTrackMenu::lockBpm(bool lock) {
    const auto progressLabelText = lock
            ? tr("Locking BPM of %n track(s)", "", getTrackCount())
            : tr("Unlocking BPM of %n track(s)", "", getTrackCount());
    const auto trackOperator =
            LockBpmTrackPointerOperation(lock);
    applyTrackPointerOperation(
            progressLabelText,
            &trackOperator);
}

namespace {

class SetRatingTrackPointerOperation : public mixxx::TrackPointerOperation {
  public:
    explicit SetRatingTrackPointerOperation(const int rating)
            : m_rating(rating) {
    }

  private:
    void doApply(
            const TrackPointer& pTrack) const override {
        pTrack->setRating(m_rating);
    }

    const int m_rating;
};

} // anonymous namespace

void WTrackMenu::slotSetRating(int rating) {
    if (!mixxx::TrackRecord::isValidRating(rating)) {
        return;
    }

    const auto progressLabelText =
            tr("Setting rating of %n track(s)", "", getTrackCount());
    const auto trackOperator =
            SetRatingTrackPointerOperation(rating);
    applyTrackPointerOperation(
            progressLabelText,
            &trackOperator);

    hide();
}

namespace {

class SetColorTrackPointerOperation : public mixxx::TrackPointerOperation {
  public:
    explicit SetColorTrackPointerOperation(const mixxx::RgbColor::optional_t& color)
            : m_color(color) {
    }

  private:
    void doApply(
            const TrackPointer& pTrack) const override {
        pTrack->setColor(m_color);
    }

    const mixxx::RgbColor::optional_t m_color;
};

} // anonymous namespace

void WTrackMenu::slotColorPicked(const mixxx::RgbColor::optional_t& color) {
    const auto progressLabelText =
            tr("Setting color of %n track(s)", "", getTrackCount());
    const auto trackOperator =
            SetColorTrackPointerOperation(color);
    applyTrackPointerOperation(
            progressLabelText,
            &trackOperator);

    hide();
}

#ifdef __STEM__
void WTrackMenu::loadSelectionToGroup(const QString& group,
        mixxx::StemChannelSelection stemMask,
        bool play) {
#else
void WTrackMenu::loadSelectionToGroup(const QString& group,
        bool play) {
#endif
    TrackPointer pTrack = getFirstTrackPointer();
    if (!pTrack) {
        return;
    }

    // If the track load override is disabled, check to see if a track is
    // playing before trying to load it
    if (!(m_pConfig->getValueString(
                           ConfigKey("[Controls]", "AllowTrackLoadToPlayingDeck"))
                        .toInt())) {
        // TODO(XXX): Check for other than just the first preview deck.
        if (group != "[PreviewDeck1]" &&
                ControlObject::get(ConfigKey(group, "play")) > 0.0) {
            return;
        }
    }

    // TODO: load track from this class without depending on
    // external slot to load track
#ifdef __STEM__
    emit loadTrackToPlayer(pTrack, group, stemMask, play);
#else
    emit loadTrackToPlayer(pTrack, group, play);
#endif
}

namespace {

class ResetPlayCounterTrackPointerOperation : public mixxx::TrackPointerOperation {
  private:
    void doApply(
            const TrackPointer& pTrack) const override {
        pTrack->resetPlayCounter();
    }
};

} // anonymous namespace

//slot for reset played count, sets count to 0 of one or more tracks
void WTrackMenu::slotClearPlayCount() {
    const auto progressLabelText =
            tr("Resetting play count of %n track(s)", "", getTrackCount());
    const auto trackOperator =
            ResetPlayCounterTrackPointerOperation();
    applyTrackPointerOperation(
            progressLabelText,
            &trackOperator);
}

namespace {

class SetPlayedStatusTrackPointerOperation : public mixxx::TrackPointerOperation {
  public:
    explicit SetPlayedStatusTrackPointerOperation(bool played)
            : m_played(played) {
    }

    /// The tracks this operation touched, so the caller can propagate the
    /// played state to their related tracks in one batch afterwards rather
    /// than re-scanning the library once per selected track (Andy, IDEA-09).
    const QList<TrackPointer>& markedTracks() const {
        return m_markedTracks;
    }

  private:
    void doApply(
            const TrackPointer& pTrack) const override {
        // Only set the played status; leave the play count untouched
        // (same semantics as the playlist-level mark all played/unplayed).
        pTrack->updatePlayedStatusKeepPlayCount(m_played);
        m_markedTracks.append(pTrack);
    }

    const bool m_played;
    // doApply() is const by interface, and ModalTrackBatchOperationProcessor
    // runs it synchronously on this thread, so collecting here is safe.
    mutable QList<TrackPointer> m_markedTracks;
};

} // anonymous namespace

void WTrackMenu::slotMarkAsPlayed() {
    const auto progressLabelText =
            tr("Marking %n track(s) as played", "", getTrackCount());
    const auto trackOperator =
            SetPlayedStatusTrackPointerOperation(true);
    applyTrackPointerOperation(
            progressLabelText,
            &trackOperator);
    propagatePlayedStateToRelatedTracks(trackOperator.markedTracks(), true);
    // andy-custom CP130: a recorded set takes its songs along.
    mixxx::settracklist::markSetsOf(m_pLibrary->trackCollectionManager(),
            m_pConfig,
            trackOperator.markedTracks(),
            true);
}

void WTrackMenu::slotMarkAsUnplayed() {
    const auto progressLabelText =
            tr("Marking %n track(s) as unplayed", "", getTrackCount());
    const auto trackOperator =
            SetPlayedStatusTrackPointerOperation(false);
    applyTrackPointerOperation(
            progressLabelText,
            &trackOperator);
    propagatePlayedStateToRelatedTracks(trackOperator.markedTracks(), false);
    // andy-custom CP130: a recorded set takes its songs along.
    mixxx::settracklist::markSetsOf(m_pLibrary->trackCollectionManager(),
            m_pConfig,
            trackOperator.markedTracks(),
            false);
}

void WTrackMenu::slotRateOrTagForFiles() {
    // CP152: same tag box as Ctrl+T (Library::tagTracks).
    const TrackPointerList tracks = getTrackPointers();
    if (tracks.isEmpty() || !m_pLibrary) {
        return;
    }
    m_pLibrary->tagTracks(tracks, parentWidget() ? parentWidget() : this);
}

void WTrackMenu::propagatePlayedStateToRelatedTracks(
        const QList<TrackPointer>& markedTracks, bool played) {
    // Andy (IDEA-09): marking tracks played by hand marks the other copies of
    // those songs too. FlagOnly - the operation above left the play count
    // alone, so the related tracks must not gain one either.
    mixxx::relatedtracks::propagatePlayedStateForTracks(
            m_pLibrary->trackCollectionManager(),
            m_pConfig,
            markedTracks,
            played,
            mixxx::relatedtracks::PlayCountMode::FlagOnly);
}

namespace {

class ResetBeatsTrackPointerOperation : public mixxx::TrackPointerOperation {
  private:
    void doApply(
            const TrackPointer& pTrack) const override {
        pTrack->trySetBeats(mixxx::BeatsPointer());
    }
};

} // anonymous namespace

void WTrackMenu::clearBeats() {
    const auto progressLabelText =
            tr("Resetting beats of %n track(s)", "", getTrackCount());
    const auto trackOperator =
            ResetBeatsTrackPointerOperation();
    applyTrackPointerOperation(
            progressLabelText,
            &trackOperator);
}

void WTrackMenu::slotClearBeats() {
    clearBeats();
}

namespace {

class ResetRatingTrackPointerOperation : public mixxx::TrackPointerOperation {
  private:
    void doApply(
            const TrackPointer& pTrack) const override {
        pTrack->resetRating();
    }
};

} // anonymous namespace

//slot for reset played count, sets count to 0 of one or more tracks
void WTrackMenu::slotClearRating() {
    const auto progressLabelText =
            tr("Clearing rating of %n track(s)", "", getTrackCount());
    const auto trackOperator =
            ResetRatingTrackPointerOperation();
    applyTrackPointerOperation(
            progressLabelText,
            &trackOperator);
}

namespace {

class ClearCommentTrackPointerOperation : public mixxx::TrackPointerOperation {
  private:
    void doApply(
            const TrackPointer& pTrack) const override {
        pTrack->clearComment();
    }
};

} // anonymous namespace

//slot for clearing the comment field of one or more tracks
void WTrackMenu::slotClearComment() {
    const auto progressLabelText =
            tr("Clearing comment of %n track(s)", "", getTrackCount());
    const auto trackOperator =
            ClearCommentTrackPointerOperation();
    applyTrackPointerOperation(
            progressLabelText,
            &trackOperator);
}

namespace {

class RemoveCuesOfTypeTrackPointerOperation : public mixxx::TrackPointerOperation {
  public:
    explicit RemoveCuesOfTypeTrackPointerOperation(mixxx::CueType cueType)
            : m_cueType(cueType) {
    }

  private:
    void doApply(
            const TrackPointer& pTrack) const override {
        pTrack->removeCuesOfType(m_cueType);
    }

    const mixxx::CueType m_cueType;
};

class ResetMainCueTrackPointerOperation : public mixxx::TrackPointerOperation {
  public:
    explicit ResetMainCueTrackPointerOperation(UserSettingsPointer pConfig)
            : m_pConfig(pConfig) {
    }

  private:
    void doApply(
            const TrackPointer& pTrack) const override {
        pTrack->removeCuesOfType(mixxx::CueType::MainCue);
        CuePointer pN60dBSound = pTrack->findCueByType(mixxx::CueType::N60dBSound);
        if (pN60dBSound) {
            mixxx::audio::FramePos firstSound = pN60dBSound->getPosition();
            if (firstSound.isValid()) {
                AnalyzerSilence::setupMainAndIntroCue(pTrack.get(), firstSound, m_pConfig.data());
            }
        }
    }

    UserSettingsPointer m_pConfig;
};

class ResetIntroTrackPointerOperation : public mixxx::TrackPointerOperation {
  public:
    explicit ResetIntroTrackPointerOperation(UserSettingsPointer pConfig)
            : m_pConfig(pConfig) {
    }

  private:
    void doApply(
            const TrackPointer& pTrack) const override {
        pTrack->removeCuesOfType(mixxx::CueType::Intro);
        CuePointer pN60dBSound = pTrack->findCueByType(mixxx::CueType::N60dBSound);
        if (pN60dBSound) {
            mixxx::audio::FramePos firstSound = pN60dBSound->getPosition();
            if (firstSound.isValid()) {
                AnalyzerSilence::setupMainAndIntroCue(pTrack.get(), firstSound, m_pConfig.data());
            }
        }
    }

    UserSettingsPointer m_pConfig;
};

class ResetOutroTrackPointerOperation : public mixxx::TrackPointerOperation {
  public:
    explicit ResetOutroTrackPointerOperation() {
    }

  private:
    void doApply(
            const TrackPointer& pTrack) const override {
        pTrack->removeCuesOfType(mixxx::CueType::Outro);
        CuePointer pN60dBSound = pTrack->findCueByType(mixxx::CueType::N60dBSound);
        if (pN60dBSound) {
            mixxx::audio::FramePos lastSound = pN60dBSound->getEndPosition();
            if (lastSound.isValid()) {
                AnalyzerSilence::setupOutroCue(pTrack.get(), lastSound);
            }
        }
    }
};

class SortHotcuesByPositionTrackPointerOperation : public mixxx::TrackPointerOperation {
  public:
    explicit SortHotcuesByPositionTrackPointerOperation(HotcueSortMode sortMode)
            : m_sortMode(sortMode) {
    }

  private:
    void doApply(const TrackPointer& pTrack) const override {
        pTrack->setHotcueIndicesSortedByPosition(m_sortMode);
    }
    HotcueSortMode m_sortMode;
};

} // anonymous namespace

void WTrackMenu::slotResetMainCue() {
    const auto progressLabelText =
            tr("Removing main cue from %n track(s)", "", getTrackCount());
    const auto trackOperator =
            ResetMainCueTrackPointerOperation(m_pConfig);
    applyTrackPointerOperation(
            progressLabelText,
            &trackOperator);
}

void WTrackMenu::slotResetOutroCue() {
    const auto progressLabelText =
            tr("Removing outro cue from %n track(s)", "", getTrackCount());
    const auto trackOperator =
            ResetOutroTrackPointerOperation();
    applyTrackPointerOperation(
            progressLabelText,
            &trackOperator);
}

void WTrackMenu::slotResetIntroCue() {
    const auto progressLabelText =
            tr("Removing intro cue from %n track(s)", "", getTrackCount());
    const auto trackOperator =
            ResetIntroTrackPointerOperation(m_pConfig);
    applyTrackPointerOperation(
            progressLabelText,
            &trackOperator);
}

void WTrackMenu::slotClearLoops() {
    const auto progressLabelText =
            tr("Removing loop cues from %n track(s)", "", getTrackCount());
    const auto trackOperator =
            RemoveCuesOfTypeTrackPointerOperation(mixxx::CueType::Loop);
    applyTrackPointerOperation(
            progressLabelText,
            &trackOperator);
}

void WTrackMenu::slotClearHotCues() {
    const auto progressLabelText =
            tr("Removing hot cues from %n track(s)", "", getTrackCount());
    const auto trackOperator =
            RemoveCuesOfTypeTrackPointerOperation(mixxx::CueType::HotCue);
    applyTrackPointerOperation(
            progressLabelText,
            &trackOperator);
}

void WTrackMenu::slotSortHotcuesByPosition(HotcueSortMode sortMode) {
    QString progressLabelText;
    switch (sortMode) {
    case HotcueSortMode::RemoveOffsets:
        progressLabelText = tr(
                "Sorting hotcues of %n track(s) by position (remove offsets)",
                "",
                getTrackCount());
        break;
    case HotcueSortMode::KeepOffsets:
        progressLabelText =
                tr("Sorting hotcues of %n track(s) by position", "", getTrackCount());
        break;
    }
    const auto trackOperator =
            SortHotcuesByPositionTrackPointerOperation(sortMode);
    applyTrackPointerOperation(
            progressLabelText,
            &trackOperator);
}

namespace {

class ResetKeysTrackPointerOperation : public mixxx::TrackPointerOperation {
  private:
    void doApply(
            const TrackPointer& pTrack) const override {
        pTrack->resetKeys();
    }
};

} // anonymous namespace

void WTrackMenu::slotClearKey() {
    const auto progressLabelText =
            tr("Resetting keys of %n track(s)", "", getTrackCount());
    const auto trackOperator =
            ResetKeysTrackPointerOperation();
    applyTrackPointerOperation(
            progressLabelText,
            &trackOperator);
}

namespace {

class ResetReplayGainTrackPointerOperation : public mixxx::TrackPointerOperation {
  private:
    void doApply(
            const TrackPointer& pTrack) const override {
        pTrack->setReplayGain(mixxx::ReplayGain());
    }
};

} // anonymous namespace

void WTrackMenu::slotClearReplayGain() {
    const auto progressLabelText =
            tr("Resetting replay gain of %n track(s)", "", getTrackCount());
    const auto trackOperator =
            ResetReplayGainTrackPointerOperation();
    applyTrackPointerOperation(
            progressLabelText,
            &trackOperator);
}

namespace {

class ResetWaveformTrackPointerOperation : public mixxx::TrackPointerOperation {
  public:
    explicit ResetWaveformTrackPointerOperation(AnalysisDao& analysisDao)
            : m_analysisDao(analysisDao) {
    }

  private:
    void doApply(
            const TrackPointer& pTrack) const override {
        m_analysisDao.deleteAnalysesForTrack(pTrack->getId());
        pTrack->setWaveform(WaveformPointer());
        pTrack->setWaveformSummary(WaveformPointer());
        // We Remove the invisible AudibleSound cue here as well, because the
        // same reasons that apply for reanalyze of the waveforms applies also
        // for the AudibleSound cue.
        pTrack->removeCuesOfType(mixxx::CueType::N60dBSound);
    }

    AnalysisDao& m_analysisDao;
};

} // anonymous namespace

void WTrackMenu::slotClearWaveform() {
    const auto progressLabelText =
            tr("Resetting waveform of %n track(s)", "", getTrackCount());
    AnalysisDao& analysisDao =
            m_pLibrary->trackCollectionManager()->internalCollection()->getAnalysisDAO();
    const auto trackOperator =
            ResetWaveformTrackPointerOperation(analysisDao);
    applyTrackPointerOperation(
            progressLabelText,
            &trackOperator);
}

namespace {

class ClearAllPerformanceMetadataTrackPointerOperation : public mixxx::TrackPointerOperation {
  public:
    explicit ClearAllPerformanceMetadataTrackPointerOperation(AnalysisDao& analysisDao)
            : m_removeMainCue(mixxx::CueType::MainCue),
              m_removeIntroCue(mixxx::CueType::Intro),
              m_removeOutroCue(mixxx::CueType::Outro),
              m_removeHotCues(mixxx::CueType::HotCue),
              m_removeLoopCues(mixxx::CueType::Loop),
              m_resetWaveform(analysisDao) {
    }

  private:
    void doApply(
            const TrackPointer& pTrack) const override {
        m_resetBeats.apply(pTrack);
        m_resetPlayCounter.apply(pTrack);
        m_removeMainCue.apply(pTrack);
        m_removeHotCues.apply(pTrack);
        m_removeLoopCues.apply(pTrack);
        m_resetKeys.apply(pTrack);
        m_resetReplayGain.apply(pTrack);
        m_resetWaveform.apply(pTrack);
        m_resetRating.apply(pTrack);
        m_removeIntroCue.apply(pTrack);
        m_removeOutroCue.apply(pTrack);
    }

    const ResetBeatsTrackPointerOperation m_resetBeats;
    const ResetPlayCounterTrackPointerOperation m_resetPlayCounter;
    const RemoveCuesOfTypeTrackPointerOperation m_removeMainCue;
    const RemoveCuesOfTypeTrackPointerOperation m_removeIntroCue;
    const RemoveCuesOfTypeTrackPointerOperation m_removeOutroCue;
    const RemoveCuesOfTypeTrackPointerOperation m_removeHotCues;
    const RemoveCuesOfTypeTrackPointerOperation m_removeLoopCues;
    const ResetKeysTrackPointerOperation m_resetKeys;
    const ResetReplayGainTrackPointerOperation m_resetReplayGain;
    const ResetWaveformTrackPointerOperation m_resetWaveform;
    const ResetRatingTrackPointerOperation m_resetRating;
};

} // anonymous namespace

void WTrackMenu::slotClearAllMetadata() {
    const auto progressLabelText =
            tr("Resetting all performance metadata of %n track(s)", "", getTrackCount());
    AnalysisDao& analysisDao =
            m_pLibrary->trackCollectionManager()->internalCollection()->getAnalysisDAO();
    const auto trackOperator =
            ClearAllPerformanceMetadataTrackPointerOperation(analysisDao);
    applyTrackPointerOperation(
            progressLabelText,
            &trackOperator);
}

namespace {

class RemoveTrackFilesFromDiskTrackPointerOperation : public mixxx::TrackPointerOperation {
  public:
    const QList<TrackRef>& getTracksToPurge() const {
        return mTracksToPurge;
    }
    const QList<QString>& getTracksToKeep() const {
        return mTracksToKeep;
    }

  private:
    mutable QList<TrackRef> mTracksToPurge;
    mutable QList<QString> mTracksToKeep;

    void doApply(
            const TrackPointer& pTrack) const override {
        auto trackRef = TrackRef::fromFileInfo(
                pTrack->getFileInfo(),
                pTrack->getId());
        VERIFY_OR_DEBUG_ASSERT(trackRef.isValid()) {
            return;
        }
        QString location = pTrack->getLocation();
        QFile file(location);
#if QT_VERSION < QT_VERSION_CHECK(5, 15, 0)
        if (file.exists() && !file.remove()) {
#else
        if (file.exists() && !file.moveToTrash()) {
#endif
            // Deletion failed, log warning and queue location for the
            // Failed Deletions warning.
            qWarning()
                    << "Queued file"
                    << location
                    << "could not be deleted. Track is not purged";
            mTracksToKeep.append(location);
        } else {
            // File doesn't exist or was deleted.
            // Note: we must NOT purge every single track here since
            // TrackDAO::afterPurgingTracks would enforce a track model update (select())
            // So we add it to the purge queue and purge all tracks at once
            // in slotRemoveFromDisk() afterwards.
            mTracksToPurge.append(trackRef);
        }
    }
};

} // anonymous namespace

void WTrackMenu::slotRemoveFromDisk() {
    QStringList locations;
    if (m_pTrackModel) {
        const auto trackRefs = getTrackRefs();
        locations.reserve(trackRefs.size());
        for (const auto& trackRef : trackRefs) {
            QString location = trackRef.getLocation();
            locations.append(location);
        }
        locations.removeDuplicates();
    } else if (m_pTrack) {
        QString location = m_pTrack->getLocation();
        locations.append(location);
    } else {
        return;
    }

    {
        QDialog dlgDelConfirm;

        // Prepare the delete confirmation dialog.
        // First, create the list view for the files to be deleted
        // NOTE(ronso0) We could also make this a table to allow showing
        // artist and title if file names don't suffice to identify tracks.
        auto pDelListWidget = make_parented<QListWidget>(&dlgDelConfirm);
        pDelListWidget->setSizePolicy(QSizePolicy(QSizePolicy::Minimum,
                QSizePolicy::MinimumExpanding));
        pDelListWidget->setFocusPolicy(Qt::ClickFocus);
        pDelListWidget->addItems(locations);
        mixxx::widgethelper::growListWidget(*pDelListWidget, *this);

        QString delWarningText;
        if (m_pTrackModel) {
#if QT_VERSION < QT_VERSION_CHECK(5, 15, 0)
            delWarningText = tr("Permanently delete these files from disk?") +
                    QStringLiteral("<br><br><b>") +
                    tr("This can not be undone!") + QStringLiteral("</b>");
#else
            delWarningText = tr("Move these files to the trash bin?");
#endif
        } else { // track menu of track labels
#if QT_VERSION < QT_VERSION_CHECK(5, 15, 0)
            delWarningText =
                    tr("Permanently delete this track file from disk?") +
                    QStringLiteral("<br><br><b>") +
                    tr("This can not be undone!") + QStringLiteral("</b>");
#else
            delWarningText = tr("Move this track file to the trash bin?");
#endif
        }
        delWarningText.append(QStringLiteral("<br><br>"));
        if (m_pTrackModel) {
            delWarningText.append(tr(
                    "All decks where these tracks are loaded will be "
                    "stopped and the tracks will be ejected."));
        } else {
            delWarningText.append(tr(
                    "All decks where this track is loaded will be "
                    "stopped and the track will be ejected."));
        }

        // Setup the warning message and dialog buttons
        auto pDelWarning = make_parented<QLabel>(&dlgDelConfirm);
        pDelWarning->setText(delWarningText);
        pDelWarning->setTextFormat(Qt::RichText);
        pDelWarning->setSizePolicy(QSizePolicy(QSizePolicy::Minimum,
                QSizePolicy::Minimum));

        auto pDelButtons = make_parented<QDialogButtonBox>(&dlgDelConfirm);
        QPushButton* cancelBtn = pDelButtons->addButton(
                tr("Cancel"),
                QDialogButtonBox::RejectRole);
        QPushButton* deleteBtn = pDelButtons->addButton(
#if QT_VERSION < QT_VERSION_CHECK(5, 15, 0)
                tr("Delete Files"),
#else
                tr("Okay"),
#endif
                QDialogButtonBox::AcceptRole);
        cancelBtn->setDefault(true);

        // Populate the main layout
        auto pDelLayout = make_parented<QVBoxLayout>(&dlgDelConfirm);
        pDelLayout->addWidget(pDelListWidget);
        pDelLayout->addWidget(pDelWarning);
        pDelLayout->addWidget(pDelButtons);

        dlgDelConfirm.setModal(true); // just to be sure
#if QT_VERSION < QT_VERSION_CHECK(5, 15, 0)
        dlgDelConfirm.setWindowTitle(tr("Delete Track Files"));
#else
        dlgDelConfirm.setWindowTitle(tr("Move Track File(s) to Trash?"));
#endif
        // This is required after customizing the buttons, otherwise neither button
        // would close the dialog.
        connect(cancelBtn, &QPushButton::clicked, &dlgDelConfirm, &QDialog::reject);
        connect(deleteBtn, &QPushButton::clicked, &dlgDelConfirm, &QDialog::accept);
        dlgDelConfirm.setLayout(pDelLayout);

        if (dlgDelConfirm.exec() == QDialog::Rejected) {
            return;
        }
    }

    // Try to keep a usable index for navigation if the track is in the
    // current track view.
    bool restoreViewState = false;
    if (m_pTrack && m_pLibrary->isTrackIdInCurrentLibraryView(m_pTrack->getId())) {
        restoreViewState = true;
        emit saveCurrentViewState();
    }
    // Stop all affected decks and eject tracks.
    const TrackPointerList tracks = getTrackPointers();
    const QStringList groups = PlayerInfo::instance().getPlayerGroupsWithTracksLoaded(tracks);
    for (const QString& group : groups) {
        ControlObject::set(ConfigKey(group, "stop"), 1.0);
        ControlObject::set(ConfigKey(group, "eject"), 1.0);
        ControlObject::set(ConfigKey(group, "eject"), 0.0);
    }

    // Set up and initiate the track batch operation
    const auto progressLabelText =
#if QT_VERSION < QT_VERSION_CHECK(5, 15, 0)
            tr("Removing %n track file(s) from disk...",
#else
            tr("Moving %n track file(s) to trash...",
#endif
                    "",
                    getTrackCount());
    const auto trackOperator =
            RemoveTrackFilesFromDiskTrackPointerOperation();
    applyTrackPointerOperation(
            progressLabelText,
            &trackOperator);

    // Purge deleted tracks and show deletion summary message.
    const QList<TrackRef> tracksToPurge(trackOperator.getTracksToPurge());
    if (!tracksToPurge.isEmpty()) {
        // Purge only those tracks whose files have actually been deleted.
        m_pLibrary->trackCollectionManager()->purgeTracks(tracksToPurge);

        if (s_showPurgeSuccessPopup) {
            // Show purge summary message
            QMessageBox msgBoxPurgeTracks;
            msgBoxPurgeTracks.setIcon(QMessageBox::Information);
            QString msgTitle;
            QString msgText;
            if (m_pTrackModel) {
#if QT_VERSION < QT_VERSION_CHECK(5, 15, 0)
                msgTitle = tr("Track Files Deleted");
#else
                msgTitle = tr("Track Files Moved To Trash");
#endif
                msgText =
#if QT_VERSION < QT_VERSION_CHECK(5, 15, 0)
                        tr("%1 track files were deleted from disk and purged "
                           "from the Mixxx database.")
#else
                        tr("%1 track files were moved to trash and purged "
                           "from the Mixxx database.")
#endif
                                .arg(QString::number(tracksToPurge.length())) +
                        QStringLiteral("<br><br>") +
                        tr("Note: if you are in the Computer or Recording view you "
                           "need to click the current view again to see changes.");
            } else {
#if QT_VERSION < QT_VERSION_CHECK(5, 15, 0)
                msgTitle = tr("Track File Deleted");
                msgText = tr(
                        "Track file was deleted from disk and purged "
                        "from the Mixxx database.");
#else
                msgTitle = tr("Track File Moved To Trash");
                msgText = tr(
                        "Track file was moved to trash and purged "
                        "from the Mixxx database.");
#endif
            }
            QCheckBox notAgainCB(tr("Don't show again during this session"));
            notAgainCB.setCheckState(Qt::Unchecked);
            msgBoxPurgeTracks.setWindowTitle(msgTitle);
            msgBoxPurgeTracks.setText(msgText);
            msgBoxPurgeTracks.setTextFormat(Qt::RichText);
            msgBoxPurgeTracks.setCheckBox(&notAgainCB);
            msgBoxPurgeTracks.setStandardButtons(QMessageBox::Ok);
            msgBoxPurgeTracks.exec();

            if (notAgainCB.isChecked()) {
                s_showPurgeSuccessPopup = false;
            }
        }
    }

    const QList<QString> tracksToKeep(trackOperator.getTracksToKeep());
    if (tracksToKeep.isEmpty()) {
        if (m_pTrackModel || restoreViewState) {
            // All selected tracks could be processed. Finish!
            emit restoreCurrentViewStateOrIndex();
        }
        return;
    }

    QDialog dlgNotDeleted;

    // Else show a message with a list of tracks that could not be deleted.
    auto pNotDeletedLabel = make_parented<QLabel>(&dlgNotDeleted);
    QString msgText;
    if (m_pTrackModel) {
        msgText =
#if QT_VERSION < QT_VERSION_CHECK(5, 15, 0)
                tr("The following %1 file(s) could not be deleted from disk")
#else
                tr("The following %1 file(s) could not be moved to trash")
#endif
                        .arg(QString::number(
                                tracksToKeep.length()));
    } else {
#if QT_VERSION < QT_VERSION_CHECK(5, 15, 0)
        msgText = tr("This track file could not be deleted from disk");
#else
        msgText = tr("This track file could not be moved to trash");
#endif
    }
    pNotDeletedLabel->setText(msgText);
    pNotDeletedLabel->setTextFormat(Qt::RichText);

    auto pNotDeletedListWidget = make_parented<QListWidget>(&dlgNotDeleted);
    pNotDeletedListWidget->setFocusPolicy(Qt::ClickFocus);
    pNotDeletedListWidget->addItems(tracksToKeep);
    mixxx::widgethelper::growListWidget(*pNotDeletedListWidget, *this);

    auto pNotDeletedButtons = make_parented<QDialogButtonBox>(&dlgNotDeleted);
    QPushButton* closeBtn = pNotDeletedButtons->addButton(
            tr("Close"),
            QDialogButtonBox::AcceptRole);

    auto pNotDeletedLayout = make_parented<QVBoxLayout>(&dlgNotDeleted);
    pNotDeletedLayout->addWidget(pNotDeletedLabel);
    pNotDeletedLayout->addWidget(pNotDeletedListWidget);
    pNotDeletedLayout->addWidget(pNotDeletedButtons);

    dlgNotDeleted.setModal(true);
    dlgNotDeleted.setWindowTitle(tr("Remaining Track File(s)"));
    dlgNotDeleted.setLayout(pNotDeletedLayout);
    // Required for being able to close the dialog
    connect(closeBtn, &QPushButton::clicked, &dlgNotDeleted, &QDialog::close);
    dlgNotDeleted.exec();
    emit restoreCurrentViewStateOrIndex();
}

void WTrackMenu::slotShowDlgTrackInfo() {
    if (isEmpty()) {
        return;
    }

    if (m_pTrackModel && getTrackCount() > 1) {
        // Use the batch editor.
        // Create a fresh dialog on invocation.
        m_pDlgTrackInfoMulti = std::make_unique<DlgTrackInfoMulti>(
                m_pConfig);
        connect(m_pDlgTrackInfoMulti.get(),
                &QDialog::finished,
                this,
                [this]() {
                    if (m_pDlgTrackInfoMulti.get() == sender()) {
                        m_pDlgTrackInfoMulti.release()->deleteLater();
                        // clear the track property name
                        m_trackProperty.clear();
                    }
                });
        QList<TrackPointer> tracks;
        tracks.reserve(getTrackCount());
        for (const auto& index : std::as_const(m_trackIndexList)) {
            const auto pTrack = m_pTrackModel->getTrack(index);
            if (pTrack) {
                tracks.append(pTrack);
            }
            // Skip unavailable tracks
        }
        m_pDlgTrackInfoMulti->loadTracks(tracks);
        m_pDlgTrackInfoMulti->show();
        m_pDlgTrackInfoMulti->focusField(m_trackProperty);
    } else {
        // Use the single-track editor with Next/Prev buttons and DlgTagFetcher.
        // Create a fresh dialog on invocation.
        m_pDlgTrackInfo = std::make_unique<DlgTrackInfo>(
                m_pConfig,
                m_pTrackModel);
        connect(m_pDlgTrackInfo.get(),
                &QDialog::finished,
                this,
                [this]() {
                    if (m_pDlgTrackInfo.get() == sender()) {
                        m_pDlgTrackInfo.release()->deleteLater();
                        // clear the track property name
                        m_trackProperty.clear();
                    }
                });
        // Method getFirstTrackPointer() is not applicable here!
        // DlgTrackInfo relies on a track model for certain operations,
        // for example show/hide the Next/Prev buttons.
        // It can be loaded with either an index (must have a model),
        // or a TrackPointer (must NOT have a model then).
        if (m_pTrackModel) {
            m_pDlgTrackInfo->loadTrack(m_trackIndexList.at(0));
        } else {
            m_pDlgTrackInfo->loadTrack(m_pTrack);
        }
        m_pDlgTrackInfo->show();
        m_pDlgTrackInfo->focusField(m_trackProperty);
    }
}

void WTrackMenu::slotShowDlgTagFetcher() {
    if (isEmpty()) {
        return;
    }
    // Create a fresh dialog on invocation
    m_pDlgTagFetcher = std::make_unique<DlgTagFetcher>(
            m_pConfig, m_pTrackModel);
    connect(m_pDlgTagFetcher.get(),
            &QDialog::finished,
            this,
            [this]() {
                if (m_pDlgTagFetcher.get() == sender()) {
                    m_pDlgTagFetcher.release()->deleteLater();
                }
            });
    // Method getFirstTrackPointer() is not applicable here!
    if (m_pTrackModel) {
        m_pDlgTagFetcher->loadTrack(m_trackIndexList.at(0));
    } else {
        m_pDlgTagFetcher->loadTrack(m_pTrack);
    }
    m_pDlgTagFetcher->show();
}

void WTrackMenu::slotAddToAutoDJBottom() {
    // append to auto DJ
    addToAutoDJ(PlaylistDAO::AutoDJSendLoc::BOTTOM);
}

void WTrackMenu::slotAddToAutoDJTop() {
    addToAutoDJ(PlaylistDAO::AutoDJSendLoc::TOP);
}

void WTrackMenu::slotAddToAutoDJReplace() {
    addToAutoDJ(PlaylistDAO::AutoDJSendLoc::REPLACE);
}

void WTrackMenu::addToAutoDJ(PlaylistDAO::AutoDJSendLoc loc) {
    const TrackIdList trackIds = getTrackIds();
    if (trackIds.empty()) {
        qWarning() << "No tracks selected for AutoDJ";
        return;
    }

    // If the "Replace" action was clicked and there are tracks in the
    // AutoDJ queue, ask for confirmation.
    PlaylistDAO& playlistDao = m_pLibrary->trackCollectionManager()
                                       ->internalCollection()
                                       ->getPlaylistDAO();
    const auto autoDjTracks = playlistDao.getAutoDJTrackIds();
    if (loc == PlaylistDAO::AutoDJSendLoc::REPLACE &&
            autoDjTracks.size() > 0 &&
            s_confirmForAutoDjReplace) {
        QMessageBox pReplaceMsg;
        pReplaceMsg.setWindowTitle(tr("Replace current Auto DJ queue?"));
        pReplaceMsg.setText(
                tr("Do you want to replace the entire Auto DJ queue with the "
                   "selected tracks?"));

        QCheckBox notAgainCB(tr("Don't ask again during this session"));
        notAgainCB.setCheckState(Qt::Unchecked);
        pReplaceMsg.setCheckBox(&notAgainCB);
        pReplaceMsg.setStandardButtons(QMessageBox::Ok | QMessageBox::Cancel);
        pReplaceMsg.setDefaultButton(QMessageBox::Cancel);

        if (pReplaceMsg.exec() == QMessageBox::Cancel) {
            return;
        }

        if (notAgainCB.isChecked()) {
            s_confirmForAutoDjReplace = false;
        }
    }

    // TODO(XXX): Care whether the append succeeded.
    m_pLibrary->trackCollectionManager()->unhideTracks(trackIds);
    playlistDao.addTracksToAutoDJQueue(trackIds, loc);
}

namespace {

class SetCoverInfoTrackPointerOperation : public mixxx::TrackPointerOperation {
  public:
    explicit SetCoverInfoTrackPointerOperation(CoverInfoRelative&& coverInfo)
            : m_coverInfo(std::move(coverInfo)) {
    }

  private:
    void doApply(
            const TrackPointer& pTrack) const override {
        pTrack->setCoverInfo(m_coverInfo);
    }

    const CoverInfoRelative m_coverInfo;
};

} // anonymous namespace

void WTrackMenu::slotCoverInfoSelected(CoverInfoRelative coverInfo) {
    const auto progressLabelText =
            tr("Setting cover art of %n track(s)", "", getTrackCount());
    const auto trackOperator =
            SetCoverInfoTrackPointerOperation(std::move(coverInfo));
    applyTrackPointerOperation(
            progressLabelText,
            &trackOperator);
}

namespace {

class ReloadCoverInfoTrackPointerOperation : public mixxx::TrackPointerOperation {
  private:
    void doApply(
            const TrackPointer& pTrack) const override {
        m_coverInfoGuesser.guessAndSetCoverInfoForTrack(pTrack);
    }

    mutable CoverInfoGuesser m_coverInfoGuesser;
};

} // anonymous namespace

void WTrackMenu::slotReloadCoverArt() {
    const auto progressLabelText =
            tr("Reloading cover art of %n track(s)", "", getTrackCount());
    const auto trackOperator =
            ReloadCoverInfoTrackPointerOperation();
    applyTrackPointerOperation(
            progressLabelText,
            &trackOperator);
}

void WTrackMenu::slotRemove() {
    if (!m_pTrackModel) {
        return;
    }
    m_pTrackModel->removeTracks(getTrackIndices());
    emit restoreCurrentViewStateOrIndex();
}

void WTrackMenu::updateReplaceWithCounterpartAction(
        bool locked, const TrackPointer& pSingleTrack) {
    // Not in history playlists: they record what was played.
    const bool visible = m_pTrackModel->hasCapabilities(TrackModel::Capability::Reorder);
    m_pReplaceWithCounterpartAct->setVisible(visible);
    if (!visible) {
        return;
    }

    // The label only needs the file names; no track loading for big selections.
    int stemCount = 0;
    int otherCount = 0;
    for (const QModelIndex& index : getTrackIndices()) {
        if (mixxx::stemoriginal::isStemFileLocation(m_pTrackModel->getTrackLocation(index))) {
            stemCount++;
        } else {
            otherCount++;
        }
    }
    QString text;
    if (stemCount > 0 && otherCount > 0) {
        text = tr("Swap Stem and Original Versions");
    } else if (stemCount > 0) {
        text = stemCount == 1 ? tr("Replace with Original") : tr("Replace with Originals");
    } else {
        text = otherCount == 1 ? tr("Replace with Stem Version")
                               : tr("Replace with Stem Versions");
    }

    bool enabled = !locked;
    if (enabled && pSingleTrack) {
        // One track: say so up front when there is nothing to swap to.
        auto* pTrackCollectionManager = m_pLibrary->trackCollectionManager();
        if (pTrackCollectionManager) {
            const QSqlDatabase database =
                    pTrackCollectionManager->internalCollection()->database();
            enabled = mixxx::stemoriginal::findCounterpartTrackId(database,
                    *pSingleTrack,
                    stemCount > 0 ? mixxx::stemoriginal::Counterpart::Original
                                  : mixxx::stemoriginal::Counterpart::Stem)
                              .isValid();
            if (!enabled) {
                text += QStringLiteral(" ") + tr("(none found)");
            }
        }
    }
    m_pReplaceWithCounterpartAct->setText(text);
    m_pReplaceWithCounterpartAct->setEnabled(enabled);
}

void WTrackMenu::slotReplaceWithCounterpart() {
    auto* pPlaylistModel = dynamic_cast<PlaylistTableModel*>(m_pTrackModel);
    if (!pPlaylistModel) {
        return;
    }
    const QModelIndexList indices = getTrackIndices();
    const int replacedCount = pPlaylistModel->replaceTracksWithCounterparts(indices);
    emit restoreCurrentViewStateOrIndex();
    const int keptCount = static_cast<int>(indices.size()) - replacedCount;
    if (keptCount > 0) {
        QMessageBox::information(nullptr,
                tr("Replace Stem / Original Versions"),
                tr("Replaced %n track(s).", "", replacedCount) + QChar(' ') +
                        tr("%n track(s) have no stem or original counterpart in "
                           "the library and were left alone.",
                                "",
                                keptCount));
    }
}

void WTrackMenu::slotHide() {
    if (!m_pTrackModel) {
        return;
    }
    m_pTrackModel->hideTracks(getTrackIndices());
    emit restoreCurrentViewStateOrIndex();
}

void WTrackMenu::slotUnhide() {
    if (!m_pTrackModel) {
        return;
    }
    m_pTrackModel->unhideTracks(getTrackIndices());
    emit restoreCurrentViewStateOrIndex();
}

void WTrackMenu::slotPurge() {
    if (!m_pTrackModel) {
        return;
    }
    m_pTrackModel->purgeTracks(getTrackIndices());
    emit restoreCurrentViewStateOrIndex();
}

void WTrackMenu::clearTrackSelection() {
    m_pTrack = nullptr;
    m_deckGroup = QString();
    m_trackIndexList.clear();
}

bool WTrackMenu::featureIsEnabled(Feature flag) const {
    bool optionIsSelected = m_eActiveFeatures.testFlag(flag);
    if (!optionIsSelected) {
        return false;
    }

    if (!m_pTrackModel) {
        return !m_eTrackModelFeatures.testFlag(flag);
    }

    const std::optional<bool> enabled = featureEnabledForTrackModel(flag,
            [this](TrackModel::Capabilities capabilities) {
                return m_pTrackModel->hasCapabilities(capabilities);
            },
            m_pLibrary != nullptr,
            m_pTrack != nullptr);
    VERIFY_OR_DEBUG_ASSERT(enabled.has_value()) {
        return false;
    }
    return *enabled;
}

// static
std::optional<bool> WTrackMenu::featureEnabledForTrackModel(Feature flag,
        const std::function<bool(TrackModel::Capabilities)>& hasCapabilities,
        bool hasLibrary,
        bool hasTrack) {
    switch (flag) {
    case Feature::AutoDJ:
        return hasCapabilities(TrackModel::Capability::AddToAutoDJ);
    case Feature::LoadTo:
        return hasCapabilities(
                       TrackModel::Capability::LoadToDeck) ||
                hasCapabilities(
                        TrackModel::Capability::LoadToSampler) ||
                hasCapabilities(
                        TrackModel::Capability::LoadToPreviewDeck);
    case Feature::Playlist:
    case Feature::Crate:
        return hasCapabilities(
                TrackModel::Capability::AddToTrackSet);
    case Feature::Remove:
        return hasCapabilities(
                       TrackModel::Capability::Remove) ||
                hasCapabilities(
                        TrackModel::Capability::RemovePlaylist) ||
                hasCapabilities(
                        TrackModel::Capability::RemoveCrate);
    case Feature::Metadata:
        return hasCapabilities(TrackModel::Capability::EditMetadata);
    case Feature::Analyze:
        return hasCapabilities(
                TrackModel::Capability::EditMetadata |
                TrackModel::Capability::Analyze);
    case Feature::Reset:
        return hasCapabilities(
                TrackModel::Capability::EditMetadata |
                TrackModel::Capability::ResetPlayed);
    case Feature::BPM:
        return hasCapabilities(TrackModel::Capability::EditMetadata);
    case Feature::Color:
        return hasCapabilities(TrackModel::Capability::EditMetadata);
    case Feature::HideUnhidePurge:
        return hasCapabilities(TrackModel::Capability::Hide) ||
                hasCapabilities(TrackModel::Capability::Unhide) ||
                hasCapabilities(TrackModel::Capability::Purge);
    case Feature::RemoveFromDisk:
        return hasCapabilities(TrackModel::Capability::RemoveFromDisk);
    case Feature::FileBrowser:
        return true;
    case Feature::FindOnWeb:
        return true;
    case Feature::Properties:
        return hasCapabilities(TrackModel::Capability::Properties);
    case Feature::SearchRelated:
        return hasLibrary;
    case Feature::SelectInLibrary:
        return hasTrack;
    // andy-custom: every new Feature needs a case here. Without one, any view
    // backed by a track model (all library/playlist/crate tables) falls into
    // `default` and silently drops the entry in release builds - which is how
    // Find Similar went missing from the library menu in CP95.
    case Feature::FindSimilar:
        return hasLibrary;
    case Feature::SwapWithStem:
        // Needs a playing position to transfer, i.e. a deck; a library row has
        // none. Deck menus have no track model and never reach this switch.
        return false;
    default:
        return std::nullopt;
    }
}
