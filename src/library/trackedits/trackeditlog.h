#pragma once

#include <QString>
#include <QStringList>


class QLineEdit;

// andy-custom: the tag list (search_tags.txt) and the comma-separated tag field
// helpers shared by the library search box (CP123) and the Ctrl+T tag box (CP152,
// tagedit.h). The CP119 "Rate / Tag for the Files" dialog and its
// track_edits.jsonl log were replaced by the tag box in CP152.
namespace mixxx::trackedits {

// The tag list from search_tags.txt (one tag per line, # = comment), looked
// up in the settings dir first, then next to the executable. File order is
// kept: it is the suggestion priority. Shared with the library search box.
QStringList loadTagList(const QString& settingsPath, QString* pLoadedFrom = nullptr);

// The comma-separated entry the cursor is in: [start, end) without the
// leading blanks; word = the typed part from start up to the cursor.
struct TagSegment {
    int start;
    int end;
    QString word;
};
TagSegment tagSegmentAt(const QString& text, int cursor);

// Replaces the entry at the cursor with tag. At the end of the text a ", "
// follows so the next tag can be typed right away. *pNewCursor = after it.
QString replaceTagSegment(const QString& text, int cursor, const QString& tag, int* pNewCursor);

// Popup tag completion for a comma-separated field (no-op without tags).
// Enter / Tab / Right take the highlighted tag. With removableTags, an entry
// starting with "-" completes from those (CP152 tag box: "-tag" removes).
void attachTagCompleter(QLineEdit* pEdit,
        const QStringList& tags,
        const QStringList& removableTags = {});

} // namespace mixxx::trackedits
