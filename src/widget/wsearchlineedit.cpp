#include "wsearchlineedit.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QCompleter>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFont>
#include <QKeyEvent>
#include <QLineEdit>
#include <QShortcut>
#include <QSizePolicy>
#include <QStringLiteral>
#include <QToolButton>

#include "library/trackedits/trackeditlog.h"
#include "moc_wsearchlineedit.cpp"
#include "preferences/configobject.h"
#include "skin/legacy/skincontext.h"
#include "util/assert.h"
#include "util/logger.h"
#include "util/parented_ptr.h"
#include "wskincolor.h"

#define ENABLE_TRACE_LOG false

namespace {

const mixxx::Logger kLogger("WSearchLineEdit");

const QColor kDefaultBackgroundColor = QColor(0, 0, 0);

const QString kDisabledText = QStringLiteral("- - -");

const QString kLibraryConfigGroup = QStringLiteral("[Library]");
const QString kSavedQueriesConfigGroup = QStringLiteral("[SearchQueries]");

// Border width, max. 2 px when focused (in official skins)
constexpr int kBorderWidth = 2;

int verifyDebouncingTimeoutMillis(int debouncingTimeoutMillis) {
    VERIFY_OR_DEBUG_ASSERT(debouncingTimeoutMillis >= WSearchLineEdit::kMinDebouncingTimeoutMillis) {
        debouncingTimeoutMillis = WSearchLineEdit::kMinDebouncingTimeoutMillis;
    }
    VERIFY_OR_DEBUG_ASSERT(debouncingTimeoutMillis <= WSearchLineEdit::kMaxDebouncingTimeoutMillis) {
        debouncingTimeoutMillis = WSearchLineEdit::kMaxDebouncingTimeoutMillis;
    }
    return debouncingTimeoutMillis;
}

} // namespace

//static
constexpr int WSearchLineEdit::kMinDebouncingTimeoutMillis;

//static
constexpr int WSearchLineEdit::kDefaultDebouncingTimeoutMillis;

//static
constexpr int WSearchLineEdit::kMaxDebouncingTimeoutMillis;

//static
constexpr int WSearchLineEdit::kSaveTimeoutMillis;

//static
constexpr int WSearchLineEdit::kMaxSearchEntries;

//static
int WSearchLineEdit::s_debouncingTimeoutMillis = kDefaultDebouncingTimeoutMillis;
bool WSearchLineEdit::s_completionsEnabled = kCompletionsEnabledDefault;
bool WSearchLineEdit::s_historyShortcutsEnabled = kHistoryShortcutsEnabledDefault;

//static
void WSearchLineEdit::setDebouncingTimeoutMillis(int debouncingTimeoutMillis) {
    s_debouncingTimeoutMillis = verifyDebouncingTimeoutMillis(debouncingTimeoutMillis);
}

// static
void WSearchLineEdit::setSearchCompletionsEnabled(bool searchCompletionsEnabled) {
    s_completionsEnabled = searchCompletionsEnabled;
}

// static
void WSearchLineEdit::setSearchHistoryShortcutsEnabled(bool searchHistoryShortcutsEnabled) {
    s_historyShortcutsEnabled = searchHistoryShortcutsEnabled;
}

WSearchLineEdit::WSearchLineEdit(QWidget* pParent, UserSettingsPointer pConfig)
        : QComboBox(pParent),
          WBaseWidget(this),
          m_pConfig(pConfig),
          m_completer(make_parented<QCompleter>(this)),
          m_clearButton(make_parented<QToolButton>(this)),
          m_lyricsButton(make_parented<QToolButton>(this)),
          m_queryEmitted(false) {
    qRegisterMetaType<FocusWidget>("FocusWidget");
    setAcceptDrops(false);
    setEditable(true);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setIconSize(QSize(0, 0));
    setInsertPolicy(QComboBox::InsertAtTop);
    setMinimumSize(0, 0);
    setSizeAdjustPolicy(QComboBox::SizeAdjustPolicy::AdjustToMinimumContentsLengthWithIcon);

    //: Shown in the library search bar when it is empty.
    lineEdit()->setPlaceholderText(tr("Search..."));

    m_completer->setModel(model());
    m_completer->setCompletionMode(QCompleter::CompletionMode::InlineCompletion);
    updateCompleter();

    // The goal is to make Esc natively close the popup, while in the line edit it
    // should move the keyboard focus to the tracks table. Unfortunately, eventFilter()
    // can't catch Esc before the popup is closed, and keyPressEvent() can't catch
    // keyPresses sent to the popup. So the only way to get this to work is to use
    // keyPressEvent() for catching all keypress events sent to the line edit,
    // while eventFilter() catches those sent to the popup.
    view()->installEventFilter(this);

    m_clearButton->setCursor(Qt::ArrowCursor);
    m_clearButton->setObjectName(QStringLiteral("SearchClearButton"));

    m_clearButton->hide();
    connect(m_clearButton,
            &QAbstractButton::clicked,
            this,
            &WSearchLineEdit::slotClearSearch);

    // andy-custom CP148: lyrics search lives in its own view (Lyrics in the sidebar);
    // this button / Ctrl+G only opens its text field. Code-side style, so every skin
    // gets it without XML changes; #SearchLyricsButton can restyle it in QSS.
    m_lyricsButton->setCursor(Qt::ArrowCursor);
    m_lyricsButton->setObjectName(QStringLiteral("SearchLyricsButton"));
    m_lyricsButton->setText(QStringLiteral("\u266A"));
    m_lyricsButton->setAutoRaise(true);
    m_lyricsButton->setFocusPolicy(Qt::NoFocus);
    m_lyricsButton->setToolTip(tr("Search lyrics") + "\n" +
            tr("Find songs by a line you remember - loose match, best first, "
               "in the Lyrics view") +
            "\n\n" + tr("Shortcut") + ": \n" + tr("Ctrl+G"));
    connect(m_lyricsButton,
            &QAbstractButton::clicked,
            this,
            &WSearchLineEdit::lyricsSearchRequested);
    // andy-custom CP149: setEditable(true) above creates the line edit AFTER this
    // button, so the line edit sat on top of it and swallowed every click (Ctrl+G
    // still worked). Keep the button above the line edit.
    m_lyricsButton->raise();
    // andy-custom CP170 (D1, Andy 2026-12-05): skin QSS rules for
    // "WSearchLineEdit QToolButton" (meant for the clear button) painted the clear
    // icon / dark text over it -> an invisible button. A widget's own style sheet
    // wins over the skin's, so give it its own readable look. And it only shows in
    // the Lyrics view (Library::lyricsViewActiveChanged); elsewhere Ctrl+G.
    m_lyricsButton->setStyleSheet(QStringLiteral(
            "QToolButton { image: none; color: #f2f2f2; font-weight: bold;"
            " background-color: rgba(255, 255, 255, 40); border: none;"
            " border-radius: 3px; padding: 0px; }"
            "QToolButton:hover { background-color: rgba(255, 255, 255, 90); }"
            "QToolButton:pressed { background-color: rgba(255, 255, 255, 140); }"));
    m_lyricsButton->hide();
    QShortcut* lyricsShortcut = new QShortcut(
            QKeySequence(tr("Ctrl+G", "Search|Search lyrics")), this);
    connect(lyricsShortcut,
            &QShortcut::activated,
            this,
            &WSearchLineEdit::lyricsSearchRequested);

    QShortcut* setFocusShortcut = new QShortcut(QKeySequence(tr("Ctrl+F", "Search|Focus")), this);
    connect(setFocusShortcut,
            &QShortcut::activated,
            this,
            &WSearchLineEdit::slotSetShortcutFocus);

    // Ctrl+Shift+F jumps to the Tracks view and focuses the search box,
    // so a playlist doesn't have to be left via the sidebar first.
    QShortcut* searchInTracksShortcut = new QShortcut(
            QKeySequence(tr("Ctrl+Shift+F", "Search|Search in Tracks")), this);
    connect(searchInTracksShortcut,
            &QShortcut::activated,
            this,
            &WSearchLineEdit::slotSearchInTracksShortcut);

    // Set up a timer to search after a few hundred milliseconds timeout.  This
    // stops us from thrashing the database if you type really fast.
    m_debouncingTimer.setSingleShot(true);
    m_saveTimer.setSingleShot(true);
    connect(&m_debouncingTimer,
            &QTimer::timeout,
            this,
            &WSearchLineEdit::slotTriggerSearch);
    connect(&m_saveTimer,
            &QTimer::timeout,
            this,
            &WSearchLineEdit::slotSaveSearch);
    connect(this,
            &QComboBox::currentTextChanged,
            this,
            &WSearchLineEdit::slotTextChanged);
    connect(this,
            QOverload<int>::of(&QComboBox::currentIndexChanged),
            this,
            &WSearchLineEdit::slotIndexChanged);

    loadQueriesFromConfig();
    loadSearchTags();

    refreshState();
}

WSearchLineEdit::~WSearchLineEdit() {
    saveQueriesInConfig();
}

void WSearchLineEdit::setup(const QDomNode& node, const SkinContext& context) {
    auto backgroundColor = kDefaultBackgroundColor;
    QString bgColorName;
    if (context.hasNodeSelectString(node, "BgColor", &bgColorName)) {
        auto namedColor = QColor(bgColorName);
        if (namedColor.isValid()) {
            backgroundColor = namedColor;
            setAutoFillBackground(true);
        } else {
            kLogger.warning()
                    << "Failed to parse background color"
                    << bgColorName;
        }
    }
    backgroundColor = WSkinColor::getCorrectColor(backgroundColor);
    kLogger.debug()
            << "Background color:"
            << backgroundColor;

    const auto defaultForegroundColor =
            QColor::fromRgb(
                    255 - backgroundColor.red(),
                    255 - backgroundColor.green(),
                    255 - backgroundColor.blue());
    auto foregroundColor = defaultForegroundColor;
    QString fgColorName;
    if (context.hasNodeSelectString(node, "FgColor", &fgColorName)) {
        auto namedColor = QColor(fgColorName);
        if (namedColor.isValid()) {
            foregroundColor = namedColor;
        } else {
            kLogger.warning()
                    << "Failed to parse foreground color"
                    << fgColorName;
        }
    }
    foregroundColor = WSkinColor::getCorrectColor(foregroundColor);
    VERIFY_OR_DEBUG_ASSERT(foregroundColor != backgroundColor) {
        kLogger.warning()
                << "Invisible foreground color - using default color as fallback";
        foregroundColor = defaultForegroundColor;
    }
    //kLogger.debug()
    //        << "Foreground color:"
    //        << foregroundColor;

    QPalette pal = palette();
    DEBUG_ASSERT(backgroundColor != foregroundColor);
    pal.setBrush(backgroundRole(), backgroundColor);
    pal.setBrush(foregroundRole(), foregroundColor);
    auto placeholderColor = foregroundColor;
    placeholderColor.setAlpha(placeholderColor.alpha() * 3 / 4); // 75% opaque
    //kLogger.debug()
    //        << "Placeholder color:"
    //        << placeholderColor;
    pal.setBrush(QPalette::PlaceholderText, placeholderColor);
    setPalette(pal);

    m_clearButton->setToolTip(tr("Clear input") + "\n" +
            tr("Clear the search bar input field") + "\n\n" +

            tr("Shortcut") + ": \n" +
            tr("Ctrl+Backspace"));

    setBaseTooltip(tr("Search", "noun") + "\n" +
            tr("Enter a string to search for") + "\n" +
            tr("Use operators like bpm:115-128, artist:BooFar, -year:1990") +
            "\n" + tr("For more information see User Manual > Mixxx Library") +
            "\n\n" +
            tr("Shortcuts") + ": \n" +
            tr("Ctrl+F") + "  " +
            tr("Focus", "Give search bar input focus") + "\n" +
            tr("Ctrl+Shift+F") + "  " +
            tr("Search in Tracks", "Switch to the Tracks view and focus the search bar") +
            "\n" + tr("Ctrl+G") + "  " + tr("Search lyrics") + "\n" +
            tr("Return") + " " +
            tr("Trigger search before search-as-you-type timeout or"
               "jump to tracks view afterwards") +
            "\n" +
            tr("Ctrl+Backspace") + "  " +
            tr("Clear input", "Clear the search bar input field") + "\n" +
            tr("Ctrl+Space") + "  " +
            tr("Toggle search history",
                    "Shows/hides the search history entries") +
            "\n" +
            tr("Delete or Backspace") + "  " + tr("Delete query from history") + "\n" +
            tr("Esc") + "  " + tr("Exit search", "Exit search bar and leave focus"));
}

void WSearchLineEdit::loadQueriesFromConfig() {
    if (!m_pConfig) {
        return;
    }
    const QList<ConfigKey> queryKeys =
            m_pConfig->getKeysWithGroup(kSavedQueriesConfigGroup);
    QSet<QString> queryStrings;
    for (const auto& queryKey : queryKeys) {
        QString queryString = m_pConfig->getValueString(queryKey).trimmed();
        if (queryString.isEmpty() || queryStrings.contains(queryString)) {
            // Don't add duplicate and remove it from the config immediately
            m_pConfig->remove(queryKey);
        } else {
            // Restore query
            addItem(queryString);
            queryStrings.insert(queryString);
        }
    }
}

void WSearchLineEdit::loadSearchTags() {
    QString loadedFrom;
    m_searchTags = mixxx::trackedits::loadTagList(
            m_pConfig ? m_pConfig->getSettingsPath() : QString(), &loadedFrom);
    if (!loadedFrom.isEmpty()) {
        kLogger.info() << "Loaded" << m_searchTags.size() << "search tags from" << loadedFrom;
    }
}

bool WSearchLineEdit::hasPendingTagCompletion() const {
    if (m_tagCompletionPrefix.isEmpty() || !hasSelectedText()) {
        return false;
    }
    const QLineEdit* pEdit = lineEdit();
    return pEdit->cursorPosition() == m_tagCompletionPrefix.size() &&
            pEdit->text().startsWith(m_tagCompletionPrefix, Qt::CaseInsensitive);
}

/// Suggest a tag for the word left of the cursor, the same way as the inline
/// history completion: the rest of the tag is appended and selected, Right
/// accepts it, typing on replaces it. The first match in the file wins, so
/// the file order sets the priority.
void WSearchLineEdit::completeSearchTag() {
    m_tagCompletionPrefix.clear();
    if (m_searchTags.isEmpty()) {
        return;
    }
    QLineEdit* pEdit = lineEdit();
    const QString text = pEdit->text();
    // Ignore a history suggestion (selected text) the completer may have added
    const int typedLen = pEdit->hasSelectedText()
            ? pEdit->selectionStart()
            : pEdit->cursorPosition();
    const int selectionEnd = pEdit->hasSelectedText()
            ? pEdit->selectionStart() + static_cast<int>(pEdit->selectedText().size())
            : typedLen;
    if (typedLen <= 0 || selectionEnd != text.size()) {
        // Only complete at the end of the query
        return;
    }
    const QString typed = text.left(typedLen);
    int wordStart = typedLen;
    while (wordStart > 0 && !typed.at(wordStart - 1).isSpace()) {
        wordStart--;
    }
    // Skip operator prefixes: "comment:", "-", quotes
    const int colon = typed.lastIndexOf(':');
    if (colon >= wordStart) {
        wordStart = colon + 1;
    }
    while (wordStart < typedLen &&
            (typed.at(wordStart) == '-' || typed.at(wordStart) == '"')) {
        wordStart++;
    }
    const QStringView word = QStringView(typed).mid(wordStart);
    if (word.size() < kMinTagCompletionChars) {
        return;
    }
    const QString* pBest = nullptr;
    for (const QString& tag : std::as_const(m_searchTags)) {
        if (tag.size() > word.size() &&
                tag.startsWith(word, Qt::CaseInsensitive)) {
            pBest = &tag;
            break;
        }
    }
    if (!pBest) {
        return;
    }
    const QString completed = typed.left(wordStart) + *pBest;
    m_tagCompletionPrefix = typed;
    pEdit->setText(completed);
    // Anchor at the end, cursor after the typed text (like QCompleter does)
    pEdit->setSelection(static_cast<int>(completed.size()),
            typedLen - static_cast<int>(completed.size()));
}

void WSearchLineEdit::saveQueriesInConfig() {
    if (!m_pConfig) {
        return;
    }
    // Delete saved queries in case the list was cleared
    const QList<ConfigKey> queryKeys =
            m_pConfig->getKeysWithGroup(kSavedQueriesConfigGroup);
    for (const auto& queryKey : queryKeys) {
        m_pConfig->remove(queryKey);
    }
    // Store queries
    for (int index = 0; index < count(); index++) {
        m_pConfig->setValue(
                ConfigKey(kSavedQueriesConfigGroup, QString::number(index)),
                itemText(index).trimmed());
    }
}

void WSearchLineEdit::resizeEvent(QResizeEvent* e) {
    QComboBox::resizeEvent(e);
    int innerHeight = height() - 2 * kBorderWidth;
    // Test if this is a vertical resize due to changed library font.
    // Assuming current button height is innerHeight from last resize,
    // we will resize the Clear button icon only if height has changed.
    if (m_clearButton->size().height() != innerHeight) {
        QSize newSize = QSize(innerHeight, innerHeight);
        m_clearButton->resize(newSize);
        m_clearButton->setIconSize(newSize);
        m_lyricsButton->resize(newSize);
        // Needed to update the Clear button and the down arrow
        // after skin change/reload.
        refreshState();
    }
    int top = rect().top() + kBorderWidth;
    if (layoutDirection() == Qt::LeftToRight) {
        m_clearButton->move(rect().right() -
                        static_cast<int>(1.7 * innerHeight) - kBorderWidth,
                top);
        m_lyricsButton->move(rect().right() -
                        static_cast<int>(2.7 * innerHeight) - kBorderWidth,
                top);
    } else {
        m_clearButton->move(static_cast<int>(0.7 * innerHeight) + kBorderWidth,
                top);
        m_lyricsButton->move(static_cast<int>(1.7 * innerHeight) + kBorderWidth,
                top);
    }
    // andy-custom CP149: a skin reload can re-stack the children; stay clickable.
    m_lyricsButton->raise();
}

void WSearchLineEdit::slotSetLyricsButtonVisible(bool visible) {
    m_lyricsButton->setVisible(visible);
    if (visible) {
        m_lyricsButton->raise();
    }
}

QString WSearchLineEdit::getSearchText() const {
    if (isEnabled()) {
        DEBUG_ASSERT(!currentText().isNull());
        QString text = currentText();
        if (hasPendingTagCompletion()) {
            // Search for the typed text until the tag is accepted with Right
            return m_tagCompletionPrefix;
        }
        QCompleter* pCompleter = completer();
        if (pCompleter && hasSelectedText()) {
            if (text.startsWith(pCompleter->completionPrefix()) &&
                    pCompleter->completionPrefix().size() == lineEdit()->cursorPosition()) {
                // Search for the entered text until the user has accepted the
                // completion by pressing Enter or changed/deselected the selected
                // completion text with Right or Left key
                return pCompleter->completionPrefix();
            }
        }
        return text;
    } else {
        return QString();
    }
}

bool WSearchLineEdit::eventFilter(QObject* obj, QEvent* event) {
    if (event->type() == QEvent::KeyPress) {
        QKeyEvent* keyEvent = static_cast<QKeyEvent*>(event);
        const int key = keyEvent->key();
        // Esc has already closed the popup by now and we don't want to process it.
        // We don't need to handle Up/Down in the popup either.
        // Any other keypress is forwarded.
        if (key != Qt::Key_Escape &&
                key != Qt::Key_Down &&
                key != Qt::Key_Up) {
            keyPressEvent(keyEvent);
            return true;
        }
    }
    return QComboBox::eventFilter(obj, event);
}

void WSearchLineEdit::keyPressEvent(QKeyEvent* keyEvent) {
    int currentTextIndex = 0;
    switch (keyEvent->key()) {
    // Ctrl + F is handled in slotSetShortcutFocus()
    case Qt::Key_Backspace:
    case Qt::Key_Delete:
        // If the popup is open remove the highlighted item from the list
        if (view()->isVisible()) {
            deleteSelectedListItem();
            return;
        }
        break;
    case Qt::Key_Up:
        // If we're at the top of the list the Up key clears the search bar,
        // no matter if it's a saved or unsaved query.
        // Otherwise Up is handled by the combobox itself.
        if (!s_historyShortcutsEnabled) {
            return;
        }
        currentTextIndex = findCurrentTextIndex();
        if (currentTextIndex == 0 ||
                (currentTextIndex == -1 && !currentText().isEmpty())) {
            slotClearSearch();
            return;
        }
        break;
    case Qt::Key_Down:
        // After clearing the text field the Down key
        // is expected to show the latest query
        if (!s_historyShortcutsEnabled) {
            return;
        }
        if (currentText().isEmpty()) {
            setCurrentIndex(0);
            return;
        }
        // After entering a new search query the Down key saves the query,
        // then selects the previous query
        if (findCurrentTextIndex() == -1) {
            slotSaveSearch();
        }
        break;
    case Qt::Key_Left:
    case Qt::Key_Right: {
        // Both keys may change or clear the selection (suggested completion).
        const bool hadSelectedTextBeforeKeyPressed = hasSelectedText();
        QComboBox::keyPressEvent(keyEvent);
        if (hadSelectedTextBeforeKeyPressed && !hasSelectedText()) {
            // Selection is removed, search the full text now.
            triggerSearchDebounced();
        }
        return;
    }
    case Qt::Key_Enter:
    case Qt::Key_Return: {
        if (slotClearSearchIfClearButtonHasFocus()) {
            return;
        }
        if (hasPendingTagCompletion()) {
            // andy-custom: search for the typed text (Right accepts the tag). The
            // line edit must not see this Enter: it would replace the suggested
            // tag with a saved search that starts with the same letters.
            slotTriggerSearch();
            return;
        }
        if (hasSelectedText()) {
            QComboBox::keyPressEvent(keyEvent);
            slotTriggerSearch();
            return;
        }

        if (findCurrentTextIndex() == -1) {
            slotSaveSearch();
        }
        // Jump to tracks if search signal was already emitted
        if (!m_queryEmitted) {
            slotTriggerSearch();
        } else {
            emit setLibraryFocus(FocusWidget::TracksTable);
        }
        return;
    }
    case Qt::Key_Space:
        // Open/close popup with Ctrl + space
        if (s_historyShortcutsEnabled && keyEvent->modifiers() == Qt::ControlModifier) {
            if (view()->isVisible()) {
                hidePopup();
            } else {
                showPopup();
            }
            return;
        }
        // Space in popup emulates Return press
        if (view()->isVisible()) {
            QKeyEvent returnPress(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
            QApplication::sendEvent(view(), &returnPress);
            return;
        }
        break;
    case Qt::Key_Escape:
        emit setLibraryFocus(FocusWidget::TracksTable);
        return;
    default:
        // Don't change the query while the popup is open. This would cause the
        // same weird vertical squeezing like removing the current index.
        if (view()->isVisible()) {
            return;
        }
        break;
    }

    QComboBox::keyPressEvent(keyEvent);

    const QString keyText = keyEvent->text();
    if (keyText.size() == 1 && keyText.at(0).isPrint() && !keyText.at(0).isSpace() &&
            !(keyEvent->modifiers() & (Qt::ControlModifier | Qt::AltModifier))) {
        completeSearchTag();
    } else if (keyEvent->key() != Qt::Key_Shift) {
        m_tagCompletionPrefix.clear();
    }
}

void WSearchLineEdit::focusInEvent(QFocusEvent* event) {
    if (kLogger.traceEnabled()) {
        kLogger.trace()
                << "focusInEvent";
    }
    QComboBox::focusInEvent(event);
    updateCompleter();
    updateClearAndDropdownButton(currentText());
}

void WSearchLineEdit::focusOutEvent(QFocusEvent* event) {
    if (kLogger.traceEnabled()) {
        kLogger.trace()
                << "focusOutEvent";
    }
    slotSaveSearch();
    QComboBox::focusOutEvent(event);
    if (m_debouncingTimer.isActive()) {
        // Trigger a pending search before leaving the edit box.
        // Otherwise the entered text might be ignored and get lost
        // due to the debouncing timeout!
        slotTriggerSearch();
    }
}

void WSearchLineEdit::setTextBlockSignals(const QString& text) {
    if (kLogger.traceEnabled()) {
        kLogger.trace()
                << "setTextBlockSignals"
                << text;
    }
    blockSignals(true);
    setCurrentText(text);
    blockSignals(false);
}

void WSearchLineEdit::slotDisableSearch() {
    if (kLogger.traceEnabled()) {
        kLogger.trace()
                << "slotDisableSearch";
    }
    if (!isEnabled()) {
        return;
    }
    setTextBlockSignals(kDisabledText);
    setEnabled(false);
    updateClearAndDropdownButton(QString());
}

void WSearchLineEdit::enableSearch(const QString& text) {
    if (kLogger.traceEnabled()) {
        kLogger.trace()
                << "enableSearch"
                << text;
    }
    // Set enabled BEFORE updating the edit box!
    setEnabled(true);
    updateEditBox(text);
}

void WSearchLineEdit::slotRestoreSearch(const QString& text) {
    if (kLogger.traceEnabled()) {
        kLogger.trace()
                << "slotRestoreSearch"
                << text;
    }
    // we save the current search before we switch to a new text
    slotSaveSearch();
    enableSearch(text);
}

void WSearchLineEdit::triggerSearchDebounced() {
    DEBUG_ASSERT(m_debouncingTimer.isSingleShot());
    DEBUG_ASSERT(s_debouncingTimeoutMillis >= kMinDebouncingTimeoutMillis);
    m_debouncingTimer.start(s_debouncingTimeoutMillis);
}

void WSearchLineEdit::slotTriggerSearch() {
    if (kLogger.traceEnabled()) {
        kLogger.trace()
                << "slotTriggerSearch"
                << getSearchText();
    }
    DEBUG_ASSERT(isEnabled());
    m_debouncingTimer.stop();
    emit search(getSearchText());
    m_queryEmitted = true;
}

void WSearchLineEdit::slotRefreshSearch() {
    if (!isEnabled() || getSearchText().trimmed().isEmpty()) {
        return;
    }
    slotTriggerSearch();
}

/// saves the current query as selection
void WSearchLineEdit::slotSaveSearch() {
    m_saveTimer.stop();
    if (hasPendingTagCompletion()) {
        // Don't store a tag suggestion that was never accepted.
        // The next keystroke restarts the timer.
        return;
    }
    // Keep original text for UI, potentially with trailing spaces
    int curPos = lineEdit()->cursorPosition();
    const QString origText = currentText();
    QString cText = origText;
    int cIndex = findCurrentTextIndex();
    if (kLogger.traceEnabled()) {
        kLogger.trace()
                << "save search. Text:"
                << cText
                << "| Index:"
                << cIndex
                << "| curpos:" << curPos;
    }
    if (cText.isEmpty() || !isEnabled()) {
        return;
    }

    // Reordering the history makes QComboBox briefly swap the edit text (to the
    // trimmed query, or to a sibling entry while the current one is removed).
    // Each swap would emit currentTextChanged -> slotTextChanged and re-run the
    // search for the unchanged query, which rebuilds the track table and
    // scrolls it back to the selected track 5 s after typing a query that ends
    // with a space. Saving is bookkeeping only, so keep it silent.
    blockSignals(true);
    if (cIndex > 0) {
        // If query exists and is not at the top, remove the original index
        removeItem(cIndex);
    }
    if (cIndex > 0 || cIndex == -1) {
        // If the query doesn't exist yet or was not at top, insert it at the top
        insertItem(0, cText.trimmed());
    }
    setCurrentIndex(0);

    while (count() > kMaxSearchEntries) {
        removeItem(kMaxSearchEntries);
    }
    blockSignals(false);

    if (currentText() != origText) {
        // Set the text without spaces for UI
        setTextBlockSignals(cText);
        lineEdit()->setCursorPosition(curPos);
    }
}

void WSearchLineEdit::slotMoveSelectedHistory(int steps) {
    if (!isEnabled()) {
        return;
    }
    int nIndex = currentIndex() + steps;
    // at the top we manually wrap around to the last entry.
    // at the bottom wrap-around happens automatically due to invalid nIndex.
    if (nIndex < -1) {
        nIndex = count() - 1;
    }
    setCurrentIndex(nIndex);
    m_saveTimer.stop();
}

void WSearchLineEdit::slotDeleteCurrentItem() {
    if (!isEnabled()) {
        return;
    }
    if (view()->isVisible()) {
        deleteSelectedListItem();
    } else {
        deleteSelectedComboboxItem();
    }
}

void WSearchLineEdit::deleteSelectedComboboxItem() {
    int cIndex = currentIndex();
    if (cIndex == -1) {
        return;
    } else {
        slotClearSearch();
        QComboBox::removeItem(cIndex);
    }
}

void WSearchLineEdit::deleteSelectedListItem() {
    // When the active query is removed the combobox would pick a sibling and
    // trigger a search. Avoid that, just clear the search once.
    // Also, there is a style update bug when changing the text of the hidden
    // line edit, see updateClearAndDropdownButton()
    int currViewindex = view()->currentIndex().row();
    if (currViewindex == findCurrentTextIndex()) {
        slotClearSearch();
    }
    QComboBox::removeItem(currViewindex);
    // ToDo Resize the list to new item size

    // Close the popup if all items were removed
    if (count() == 0) {
        hidePopup();
    }
}

void WSearchLineEdit::refreshState() {
    if (kLogger.traceEnabled()) {
        kLogger.trace()
                << "refreshState";
    }
    if (isEnabled()) {
        enableSearch(getSearchText());
    } else {
        slotDisableSearch();
    }
}

void WSearchLineEdit::showPopup() {
    int cIndex = findCurrentTextIndex();
    if (cIndex == -1) {
        slotSaveSearch();
    } else {
        m_saveTimer.stop();
        setCurrentIndex(cIndex);
    }
    QComboBox::showPopup();
    // When (empty) index -1 is selected in the combobox and the list view is opened
    // index 0 is auto-set but not highlighted.
    // Select first index manually (only in the list).
    if (cIndex == -1) {
        view()->selectionModel()->select(
                view()->currentIndex(),
                QItemSelectionModel::Select);
    }
}

void WSearchLineEdit::updateEditBox(const QString& text) {
    if (kLogger.traceEnabled()) {
        kLogger.trace()
                << "updateEditBox"
                << text;
    }
    DEBUG_ASSERT(isEnabled());

    if (text.isEmpty()) {
        setTextBlockSignals(QString());
    } else {
        setTextBlockSignals(text);
    }
    updateClearAndDropdownButton(text);

    // This gets rid of the blue mac highlight.
    setAttribute(Qt::WA_MacShowFocusRect, false);
}

void WSearchLineEdit::updateClearAndDropdownButton(const QString& text) {
    if (kLogger.traceEnabled()) {
        kLogger.trace()
                << "updateClearAndDropdownButton"
                << text;
    }
    // If the popup is open there's no need to further adjust the style, this is
    // invoked by focusInEvent when the popup is closed.
    // NOTE(ronso0) Also, when changing the text programmatically while the popup
    // is open this style update would cause the QLineEdit to shrink in height
    // (looks like a repaint without the padding from external stylesheets,
    // noticed on Linux. Probably related)
    if (view()->isVisible()) {
        return;
    }

    // Hide clear button if the text is empty and while placeholder is shown,
    // see disableSearch()
    m_clearButton->setVisible(!text.isEmpty());

    // Ensure the text is not obscured by the clear button. Otherwise no text,
    // no clear button, so the placeholder should use the entire width.
    const int innerHeight = height() - 2 * kBorderWidth;
    // andy-custom CP148: room for the always-visible lyrics button and the clear
    // button's slot next to it, whether or not the clear button is showing.
    const int paddingPx = 2 * innerHeight;
    const QString clearPos(layoutDirection() == Qt::RightToLeft ? "left" : "right");

    // Hide the nonfunctional drop-down button (set width to 0) if the search is disabled.
    const int dropDownWidth = isEnabled() ? static_cast<int>(innerHeight * 0.7) : 0;

    const QString styleSheet = QStringLiteral(
            "WSearchLineEdit { padding-%1: %2px; }"
            // With every paintEvent(?) the width of the drop-down button
            // is reset to default, so we need to re-adjust it.
            "WSearchLineEdit::down-arrow,"
            "WSearchLineEdit::drop-down {"
            "subcontrol-origin: padding;"
            "subcontrol-position: %1 center;"
            "width: %3; height: %4;}")
                                       .arg(clearPos,
                                               QString::number(paddingPx),
                                               QString::number(dropDownWidth),
                                               QString::number(innerHeight));
    setStyleSheet(styleSheet);
}

void WSearchLineEdit::updateCompleter() {
    if (kLogger.traceEnabled()) {
        kLogger.trace()
                << "updateCompleter";
    }

    lineEdit()->setCompleter(s_completionsEnabled ? m_completer.toWeakRef() : nullptr);
}

bool WSearchLineEdit::event(QEvent* pEvent) {
    if (pEvent->type() == QEvent::ToolTip) {
        updateTooltip();
    }
    return QComboBox::event(pEvent);
}

void WSearchLineEdit::slotClearSearch() {
    if (kLogger.traceEnabled()) {
        kLogger.trace()
                << "slotClearSearch";
    }
    if (!isEnabled()) {
        return;
    }
    // select the last entry as current before cleaning the text field
    // so arrow keys will work as expected
    setCurrentIndex(-1);
    // Clearing the edit field will engage the debouncing timer
    // and gives the user the chance for entering a new search
    // before returning the whole (and probably huge) library.
    // No need to manually trigger a search at this point!
    // See also: https://github.com/mixxxdj/mixxx/issues/8665
    // Note that just clear() would also erase all combobox items,
    // thus clear the entire search history.
    lineEdit()->clear();
    // Refocus the edit field
    setFocus(Qt::OtherFocusReason);
}

bool WSearchLineEdit::slotClearSearchIfClearButtonHasFocus() {
    if (!m_clearButton->hasFocus()) {
        return false;
    }
    slotClearSearch();
    return true;
}

void WSearchLineEdit::slotIndexChanged(int index) {
    if (index != -1) {
        m_saveTimer.stop();
    }
}

void WSearchLineEdit::slotTextChanged(const QString& text) {
    if (kLogger.traceEnabled()) {
        kLogger.trace()
                << "slotTextChanged"
                << text;
    }
    m_queryEmitted = false;
    if (!isEnabled()) {
        m_debouncingTimer.stop();
        setTextBlockSignals(kDisabledText);
        return;
    }
    updateClearAndDropdownButton(text);
    triggerSearchDebounced();
    m_saveTimer.start(kSaveTimeoutMillis);
}

void WSearchLineEdit::slotSetShortcutFocus() {
    if (hasFocus()) {
        lineEdit()->selectAll();
    } else {
        setFocus(Qt::ShortcutFocusReason);
    }
}

void WSearchLineEdit::slotSearchInTracksShortcut() {
    // Switching to Tracks restores that view's last search into the box
    // (synchronously, via Library::restoreSearch), so select it afterwards:
    // typing replaces it, Right/End keeps it.
    emit searchInTracksRequested();
    if (!hasFocus()) {
        setFocus(Qt::ShortcutFocusReason);
    }
    lineEdit()->selectAll();
}

// Use the same font as the library table and the sidebar
void WSearchLineEdit::slotSetFont(const QFont& font) {
    setFont(font);
    lineEdit()->setFont(font);
    // Decreasing the font doesn't trigger a resizeEvent,
    // so we immediately refresh the controls manually.
    updateClearAndDropdownButton(getSearchText());
}

bool WSearchLineEdit::hasSelectedText() const {
    return lineEdit()->hasSelectedText();
}
