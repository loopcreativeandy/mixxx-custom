#pragma once

#include <QModelIndex>
#include <QPointer>
#include <QVariant>

#include "library/trackset/basetracksetfeature.h"
#include "library/trackset/lyrics/lyricstablemodel.h"
#include "preferences/usersettings.h"

class Library;
class LyricsIndex;
class WLibrary;
class WLibraryTextBrowser;

/// Sidebar item "Lyrics" holding the result of the last lyrics search (andy-custom CP148,
/// Andy 2026-11-26). Works like Similar: one reusable item, the hits ranked by Match,
/// the normal search bar filters inside them. Nothing is persisted or written to the
/// database.
class LyricsFeature : public BaseTrackSetFeature {
    Q_OBJECT
  public:
    LyricsFeature(Library* pLibrary, UserSettingsPointer pConfig, LyricsIndex* pLyricsIndex);
    ~LyricsFeature() override = default;

    QVariant title() override;

    void bindLibraryWidget(WLibrary* pLibraryWidget, KeyboardEventFilter* pKeyboard) override;

    TreeItemModel* sidebarModel() const override;

    bool hasTrackTable() override {
        return true;
    }

    /// Runs a search and shows the result, selecting this item in the sidebar.
    void search(const QString& query);

    /// andy-custom CP170 (D1): is this the Lyrics view - its result table or its root
    /// page? The search bar shows the ♪ button only there.
    bool isLyricsModel(const QAbstractItemModel* pModel) const {
        return pModel == &m_lyricsTableModel;
    }
    static bool isLyricsRootView(const QString& viewName);

  public slots:
    void activate() override;
    /// The lyrics text field (♪ button / Ctrl+G): asks for a line, then search().
    void slotPromptForQuery();

  private:
    QString getRootViewHtml();
    void updateRootView();

    LyricsIndex* const m_pLyricsIndex;
    LyricsTableModel m_lyricsTableModel;
    bool m_hasResults;
    QString m_lastQuery;
    /// The last query when it matched nothing, for the root view; empty otherwise.
    QString m_noMatchesFor;
    QPointer<WLibraryTextBrowser> m_pRootView;
};
