#pragma once

#include <QPointer>
#include <QVariant>

#include "library/trackset/basetracksetfeature.h"
#include "library/trackset/unsynced/unsyncedtablemodel.h"
#include "preferences/usersettings.h"

class Library;
class WLibrary;
class WLibraryTextBrowser;

/// Sidebar item "Unsynced (N)" (andy-custom CP152, Andy 2026-12-03): the songs tagged in
/// Mixxx (Ctrl+T) whose edits are still in the outbox, i.e. not yet confirmed by the box.
/// Virtual like Similar / Lyrics: built from <settings>/track_edits/outbox.jsonl, no
/// playlist rows, nothing written to the database. N is always visible in the title.
class UnsyncedFeature : public BaseTrackSetFeature {
    Q_OBJECT
  public:
    UnsyncedFeature(Library* pLibrary, UserSettingsPointer pConfig);
    ~UnsyncedFeature() override = default;

    QVariant title() override;
    void bindLibraryWidget(WLibrary* pLibraryWidget, KeyboardEventFilter* pKeyboard) override;
    TreeItemModel* sidebarModel() const override;
    bool hasTrackTable() override {
        return true;
    }

    /// Number of songs with pending edits (as of the last refresh()).
    int count() const {
        return m_count;
    }

  public slots:
    void activate() override;
    /// Re-reads the outbox: title count, and the table if it is showing.
    void refresh();

  private:
    QString getRootViewHtml() const;
    QList<QPair<TrackId, QString>> readRows();

    UnsyncedTableModel m_unsyncedTableModel;
    int m_count;
    bool m_active;
    QPointer<WLibraryTextBrowser> m_pRootView;
};
