#include "library/trackset/unsynced/unsyncedfeature.h"

#include <QHash>
#include <QJsonObject>

#include "library/drivestems.h"
#include "library/library.h"
#include "library/trackcollection.h"
#include "library/trackcollectionmanager.h"
#include "library/trackedits/tagedit.h"
#include "library/treeitem.h"
#include "moc_unsyncedfeature.cpp"
#include "track/track.h"
#include "widget/wlibrary.h"
#include "widget/wlibrarytextbrowser.h"

namespace {

const QString kRootViewName = QStringLiteral("UNSYNCEDHOME");

} // anonymous namespace

UnsyncedFeature::UnsyncedFeature(Library* pLibrary, UserSettingsPointer pConfig)
        : BaseTrackSetFeature(pLibrary, pConfig, kRootViewName, QStringLiteral("unsynced")),
          m_unsyncedTableModel(this, pLibrary->trackCollectionManager()),
          m_count(0),
          m_active(false) {
    m_pSidebarModel->setRootItem(TreeItem::newRoot(this));
    m_count = static_cast<int>(
            mixxx::trackedits::unsyncedLocations(m_pConfig->getSettingsPath()).size());
}

QVariant UnsyncedFeature::title() {
    return tr("Unsynced (%1)").arg(m_count);
}

TreeItemModel* UnsyncedFeature::sidebarModel() const {
    return m_pSidebarModel;
}

void UnsyncedFeature::bindLibraryWidget(WLibrary* pLibraryWidget, KeyboardEventFilter* pKeyboard) {
    Q_UNUSED(pKeyboard);
    auto* pView = new WLibraryTextBrowser(pLibraryWidget);
    pView->setHtml(getRootViewHtml());
    m_pRootView = QPointer(pView);
    pLibraryWidget->registerView(kRootViewName, pView);
}

QString UnsyncedFeature::getRootViewHtml() const {
    return QStringLiteral("<html><body><h2>%1</h2><p>%2</p></body></html>")
            .arg(tr("Unsynced"),
                    tr("No tag edits are waiting for the box. Select songs and press "
                       "<b>Ctrl+T</b> to tag them; they show up here until the box has "
                       "confirmed them (Ctrl+B)."));
}

QList<QPair<TrackId, QString>> UnsyncedFeature::readRows() {
    const QList<QJsonObject> entries =
            mixxx::trackedits::readOutbox(m_pConfig->getSettingsPath());
    QStringList order;
    QHash<QString, QList<QJsonObject>> byLocation;
    for (const QJsonObject& entry : entries) {
        const QString location = entry.value(QStringLiteral("location")).toString();
        if (location.isEmpty()) {
            continue;
        }
        if (!byLocation.contains(location)) {
            order.append(location);
        }
        byLocation[location].append(entry);
    }
    m_count = static_cast<int>(order.size());
    QList<QPair<TrackId, QString>> rows;
    TrackCollectionManager* pManager = m_pLibrary->trackCollectionManager();
    const auto driveStems = mixxx::drivestems::stemsOnlyOnDrive(
            pManager->internalCollection()->database()); // CP237
    for (const QString& location : std::as_const(order)) {
        const TrackId onDrive = driveStems.value(mixxx::drivestems::pathKey(location));
        const TrackPointer pTrack = onDrive.isValid()
                ? pManager->getTrackById(onDrive)
                : pManager->getTrackByRef(TrackRef::fromFilePath(location));
        if (!pTrack) {
            continue; // the file is gone from the library; the entry stays in the outbox
        }
        rows.append({pTrack->getId(),
                UnsyncedTableModel::describeEdits(byLocation.value(location))});
    }
    return rows;
}

void UnsyncedFeature::refresh() {
    const int before = m_count;
    if (m_active) {
        m_unsyncedTableModel.setResults(readRows());
    } else {
        m_count = static_cast<int>(
                mixxx::trackedits::unsyncedLocations(m_pConfig->getSettingsPath()).size());
    }
    if (m_count != before) {
        emit featureIsLoading(this, false); // = re-read the title
    }
}

void UnsyncedFeature::activate() {
    const QList<QPair<TrackId, QString>> rows = readRows();
    emit featureIsLoading(this, false);
    if (rows.isEmpty()) {
        m_active = false;
        if (m_pRootView) {
            m_pRootView->setHtml(getRootViewHtml());
        }
        BaseTrackSetFeature::activate();
        return;
    }
    m_active = true;
    emit saveModelState();
    m_unsyncedTableModel.setResults(rows);
    emit showTrackModel(&m_unsyncedTableModel);
    emit enableCoverArtDisplay(true);
}
