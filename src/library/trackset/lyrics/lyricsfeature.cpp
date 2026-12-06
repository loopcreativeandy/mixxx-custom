#include "library/trackset/lyrics/lyricsfeature.h"

#include <QApplication>
#include <QInputDialog>
#include <QLineEdit>
#include <QUrl>

#include "library/library.h"
#include "library/lyrics/lyricsindex.h"
#include "library/trackcollectionmanager.h"
#include "library/treeitem.h"
#include "moc_lyricsfeature.cpp"
#include "widget/wlibrary.h"
#include "widget/wlibrarytextbrowser.h"

namespace {

const QString kRootViewName = QStringLiteral("LYRICSHOME");
const QString kSearchLink = QStringLiteral("lyrics:search");

} // anonymous namespace

LyricsFeature::LyricsFeature(Library* pLibrary,
        UserSettingsPointer pConfig,
        LyricsIndex* pLyricsIndex)
        : BaseTrackSetFeature(pLibrary, pConfig, kRootViewName, QStringLiteral("lyrics")),
          m_pLyricsIndex(pLyricsIndex),
          m_lyricsTableModel(this, pLibrary->trackCollectionManager()),
          m_hasResults(false) {
    // A single item with no children: it is refilled per search.
    m_pSidebarModel->setRootItem(TreeItem::newRoot(this));
}

QVariant LyricsFeature::title() {
    return tr("Lyrics");
}

TreeItemModel* LyricsFeature::sidebarModel() const {
    return m_pSidebarModel;
}

void LyricsFeature::bindLibraryWidget(WLibrary* pLibraryWidget, KeyboardEventFilter* pKeyboard) {
    Q_UNUSED(pKeyboard);
    WLibraryTextBrowser* pEdit = new WLibraryTextBrowser(pLibraryWidget);
    pEdit->setHtml(getRootViewHtml());
    pEdit->setOpenLinks(false);
    connect(pEdit, &WLibraryTextBrowser::anchorClicked, this, [this](const QUrl& link) {
        if (link.toString() == kSearchLink) {
            slotPromptForQuery();
        }
    });
    m_pRootView = QPointer(pEdit);
    pLibraryWidget->registerView(kRootViewName, pEdit);
}

void LyricsFeature::updateRootView() {
    if (m_pRootView) {
        m_pRootView->setHtml(getRootViewHtml());
    }
}

QString LyricsFeature::getRootViewHtml() {
    const QString description =
            tr("Find songs by a line you remember. Press <b>Ctrl+G</b> or the "
               "<b>♪</b> button in the search bar, type the line, press Enter. "
               "The match is loose: misheard words, a wrong pronoun or a missing word "
               "still find the song. Every song with a Match of at least %1 appears "
               "here - and always at least the %2 best - with the matched line next "
               "to it, best first. Typing in the search bar then filters within the "
               "results (bpm, energy, tags...). \U0001F442 marks lyrics that were heard "
               "by speech recognition and may contain wrong words.")
                    .arg(QString::number(m_pLyricsIndex->minScore(), 'f', 0),
                            QString::number(m_pLyricsIndex->minResults()));

    QString statusHtml;
    const LyricsIndex::Status status = m_pLyricsIndex->status();
    if (!status.loaded) {
        statusHtml = tr("No usable lyrics file: %1").arg(status.error.toHtmlEscaped());
        if (!status.filePath.isEmpty()) {
            statusHtml += QStringLiteral("<br>") +
                    tr("Expected at: %1").arg(status.filePath.toHtmlEscaped());
        }
    } else {
        statusHtml = tr("Lyrics of %1 songs, built %2.")
                             .arg(QString::number(status.songCount),
                                     status.builtAt.toHtmlEscaped());
        if (status.heardCount > 0) {
            statusHtml += QStringLiteral(" ") +
                    tr("%1 of them heard by speech recognition.")
                            .arg(QString::number(status.heardCount));
        }
        statusHtml += QStringLiteral("<br>") +
                tr("%1 of %2 library tracks have lyrics.")
                        .arg(QString::number(status.matchedCount),
                                QString::number(status.libraryTrackCount));
    }

    QString noMatchesHtml;
    if (!m_noMatchesFor.isEmpty()) {
        noMatchesHtml = QStringLiteral("<p><b>%1</b></p>")
                                .arg(tr("No song has lyrics like \"%1\".")
                                                .arg(m_noMatchesFor.toHtmlEscaped()));
    }

    return QStringLiteral(
            "<html><body><h2>%1</h2>%2<p>%3</p><p><a href=\"%4\">%5</a></p>"
            "<p><i>%6</i></p></body></html>")
            .arg(tr("Lyrics"),
                    noMatchesHtml,
                    description,
                    kSearchLink,
                    tr("Search lyrics..."),
                    statusHtml);
}

// static
bool LyricsFeature::isLyricsRootView(const QString& viewName) {
    return viewName == kRootViewName;
}

void LyricsFeature::activate() {
    if (m_hasResults) {
        emit saveModelState();
        emit showTrackModel(&m_lyricsTableModel);
        emit enableCoverArtDisplay(true);
        return;
    }
    updateRootView();
    BaseTrackSetFeature::activate();
}

void LyricsFeature::slotPromptForQuery() {
    // A plain text field (Andy: no `lyrics:"..."` syntax to type). Pre-filled with the
    // last line and selected, so typing replaces it and Enter re-runs it.
    QInputDialog dialog(QApplication::activeWindow());
    dialog.setWindowTitle(tr("Search lyrics"));
    dialog.setLabelText(tr("A line you remember (loose match - misheard words are fine):"));
    dialog.setTextValue(m_lastQuery);
    dialog.resize(480, dialog.sizeHint().height());
    if (auto* pLineEdit = dialog.findChild<QLineEdit*>()) {
        pLineEdit->setPlaceholderText(tr("e.g. as long as I'm cool"));
        pLineEdit->selectAll();
    }
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }
    const QString query = dialog.textValue().trimmed();
    if (query.isEmpty()) {
        return;
    }
    search(query);
}

void LyricsFeature::search(const QString& query) {
    m_lastQuery = query;
    const QList<LyricsIndex::Hit> hits = m_pLyricsIndex->search(query);
    m_noMatchesFor.clear();
    if (hits.isEmpty()) {
        // No lyrics file, or nothing shares a word with the query: say so in the
        // root view rather than showing an empty table with no explanation.
        m_noMatchesFor = query;
        m_hasResults = false;
        updateRootView();
        emit featureSelect(this, QModelIndex());
        BaseTrackSetFeature::activate();
        return;
    }
    m_hasResults = true;
    emit saveModelState();
    m_lyricsTableModel.setResults(hits);
    emit featureSelect(this, QModelIndex());
    emit showTrackModel(&m_lyricsTableModel);
    emit enableCoverArtDisplay(true);
}
