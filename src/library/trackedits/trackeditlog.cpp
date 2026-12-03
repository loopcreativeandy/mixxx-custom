#include "library/trackedits/trackeditlog.h"

#include <QAbstractItemView>
#include <QKeyEvent>
#include <functional>
#include <memory>
#include <algorithm>
#include <QCompleter>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QLineEdit>
#include <QStringListModel>

namespace mixxx::trackedits {

namespace {

const QString kTagListFileName = QStringLiteral("search_tags.txt");
constexpr int kMinTagCompletionChars = 2;

} // namespace

QStringList loadTagList(const QString& settingsPath, QString* pLoadedFrom) {
    // Settings dir first: it survives reinstalls. The install dir is a fallback.
    QStringList candidates;
    if (!settingsPath.isEmpty()) {
        candidates << QDir(settingsPath).filePath(kTagListFileName);
    }
    candidates << QDir(QCoreApplication::applicationDirPath()).filePath(kTagListFileName);
    for (const QString& path : std::as_const(candidates)) {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
            continue;
        }
        QStringList tags;
        while (!file.atEnd()) {
            const QString tag = QString::fromUtf8(file.readLine()).trimmed();
            if (!tag.isEmpty() && !tag.startsWith('#') && !tags.contains(tag)) {
                tags.append(tag);
            }
        }
        if (pLoadedFrom) {
            *pLoadedFrom = path;
        }
        return tags;
    }
    return {};
}

TagSegment tagSegmentAt(const QString& text, int cursor) {
    cursor = std::clamp(cursor, 0, static_cast<int>(text.size()));
    int start = static_cast<int>(text.lastIndexOf(QChar(','), cursor - 1)) + 1;
    while (start < cursor && text.at(start).isSpace()) {
        start++;
    }
    int end = static_cast<int>(text.indexOf(QChar(','), cursor));
    if (end < 0) {
        end = static_cast<int>(text.size());
    }
    return TagSegment{start, end, text.mid(start, cursor - start)};
}

QString replaceTagSegment(const QString& text, int cursor, const QString& tag, int* pNewCursor) {
    const TagSegment segment = tagSegmentAt(text, cursor);
    const QString rest = text.mid(segment.end);
    const QString before = text.left(segment.start) + tag;
    const QString result = before + (rest.isEmpty() ? QStringLiteral(", ") : rest);
    if (pNewCursor) {
        *pNewCursor = rest.isEmpty() ? static_cast<int>(result.size())
                                     : static_cast<int>(before.size());
    }
    return result;
}

namespace {

// Right arrow on an open suggestion list takes the highlighted tag (Andy's flow:
// type, Right, next tag). The popup gets the keys while it is open; QCompleter's own
// filter already treats Enter / Tab the same way. Installed after QCompleter's, so it
// runs first.
class AcceptOnRightFilter : public QObject {
  public:
    AcceptOnRightFilter(QAbstractItemView* pPopup, std::function<void(const QString&)> accept)
            : QObject(pPopup),
              m_pPopup(pPopup),
              m_accept(std::move(accept)) {
    }

    bool eventFilter(QObject* pObject, QEvent* pEvent) override {
        if (pEvent->type() == QEvent::KeyPress && m_pPopup->isVisible()) {
            const auto* pKey = static_cast<QKeyEvent*>(pEvent);
            const QModelIndex index = m_pPopup->currentIndex();
            if (pKey->key() == Qt::Key_Right && pKey->modifiers() == Qt::NoModifier &&
                    index.isValid()) {
                m_pPopup->hide();
                m_accept(index.data().toString());
                return true;
            }
        }
        return QObject::eventFilter(pObject, pEvent);
    }

  private:
    QAbstractItemView* const m_pPopup;
    const std::function<void(const QString&)> m_accept;
};

} // namespace

// Popup completion for a comma-separated tag field, like the tag completion
// in the library search box: type 2+ letters of a tag, pick it with
// Up/Down + Enter / Tab / Right (or a click), the entry is replaced and ", "
// appended. CP152: with removableTags, an entry starting with "-" completes from
// those instead (the selected songs' own tags), right after the "-".
void attachTagCompleter(QLineEdit* pEdit,
        const QStringList& tags,
        const QStringList& removableTags) {
    if (tags.isEmpty() && removableTags.isEmpty()) {
        return;
    }
    auto* pAddModel = new QStringListModel(tags, pEdit);
    auto* pRemoveModel = new QStringListModel(removableTags, pEdit);
    auto* pCompleter = new QCompleter(pAddModel, pEdit);
    pCompleter->setCaseSensitivity(Qt::CaseInsensitive);
    pCompleter->setFilterMode(Qt::MatchStartsWith);
    pCompleter->setModelSorting(QCompleter::UnsortedModel); // file order = priority
    pCompleter->setCompletionMode(QCompleter::PopupCompletion);
    pCompleter->setMaxVisibleItems(12);
    // setWidget, not QLineEdit::setCompleter: that would complete the whole
    // text instead of the entry under the cursor.
    pCompleter->setWidget(pEdit);
    // shared by the text-edited handler and the accept path
    auto pRemoveMode = std::make_shared<bool>(false);
    QObject::connect(pEdit,
            &QLineEdit::textEdited,
            pCompleter,
            [pEdit, pCompleter, pAddModel, pRemoveModel, pRemoveMode] {
                const TagSegment segment =
                        tagSegmentAt(pEdit->text(), pEdit->cursorPosition());
                const bool removeMode = segment.word.startsWith(QChar('-')) &&
                        pRemoveModel->rowCount() > 0;
                const QString prefix = removeMode ? segment.word.mid(1) : segment.word;
                if ((!removeMode && prefix.size() < kMinTagCompletionChars) ||
                        (segment.word.startsWith(QChar('-')) && !removeMode)) {
                    pCompleter->popup()->hide();
                    return;
                }
                if (removeMode != *pRemoveMode) {
                    *pRemoveMode = removeMode;
                    // the models are parented to the edit: setModel doesn't delete them
                    pCompleter->setModel(removeMode ? pRemoveModel : pAddModel);
                }
                pCompleter->setCompletionPrefix(prefix);
                if (pCompleter->completionCount() == 0) {
                    pCompleter->popup()->hide();
                    return;
                }
                pCompleter->complete();
                pCompleter->popup()->setCurrentIndex(
                        pCompleter->completionModel()->index(0, 0));
            });
    auto accept = [pEdit, pRemoveMode](const QString& tag) {
        int cursor = 0;
        const QString entry = *pRemoveMode ? QStringLiteral("-") + tag : tag;
        pEdit->setText(replaceTagSegment(pEdit->text(), pEdit->cursorPosition(), entry, &cursor));
        pEdit->setCursorPosition(cursor);
        // the tag box re-checks its warnings on textChanged
    };
    QObject::connect(pCompleter, qOverload<const QString&>(&QCompleter::activated), pEdit, accept);
    QAbstractItemView* pPopup = pCompleter->popup();
    pPopup->installEventFilter(new AcceptOnRightFilter(pPopup, accept));
}

} // namespace mixxx::trackedits
