#include "library/trackset/lyrics/lyricstablemodel.h"

#include "library/dao/trackschema.h"
#include "moc_lyricstablemodel.cpp"

LyricsTableModel::LyricsTableModel(QObject* parent,
        TrackCollectionManager* pTrackCollectionManager)
        : ResultSetTableModel(parent,
                  pTrackCollectionManager,
                  "mixxx.db.model.lyrics",
                  QStringLiteral("lyrics_results"),
                  QStringLiteral("lyrics_view"),
                  {{LIBRARYTABLE_LYRICS_MATCH,
                           QStringLiteral("REAL"),
                           ColumnCache::COLUMN_LIBRARYTABLE_LYRICS_MATCH,
                           TrackModel::SortColumnId::LyricsMatch},
                          {LIBRARYTABLE_LYRICS_LINE,
                                  QStringLiteral("TEXT"),
                                  ColumnCache::COLUMN_LIBRARYTABLE_LYRICS_LINE,
                                  TrackModel::SortColumnId::LyricsLine}}) {
    setDefaultSort(fieldIndex(ColumnCache::COLUMN_LIBRARYTABLE_LYRICS_MATCH),
            Qt::DescendingOrder);
    setSort(defaultSortColumn(), defaultSortOrder());
}

QString LyricsTableModel::displayLine(const LyricsIndex::Hit& hit) {
    // U+1F442 EAR: these lyrics were heard by speech recognition, not written down.
    return hit.heard ? QStringLiteral("\U0001F442 ") + hit.line : hit.line;
}

void LyricsTableModel::setResults(const QList<LyricsIndex::Hit>& hits) {
    QList<QVariantList> rows;
    rows.reserve(hits.size());
    for (const auto& hit : hits) {
        rows.append({hit.trackId.toVariant(), hit.score, displayLine(hit)});
    }
    replaceResults(rows, ColumnCache::COLUMN_LIBRARYTABLE_LYRICS_MATCH, Qt::DescendingOrder);
}
