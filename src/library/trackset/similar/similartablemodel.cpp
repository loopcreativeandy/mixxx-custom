#include "library/trackset/similar/similartablemodel.h"

#include <algorithm>

#include "library/dao/trackschema.h"
#include "moc_similartablemodel.cpp"

SimilarTableModel::SimilarTableModel(QObject* parent,
        TrackCollectionManager* pTrackCollectionManager)
        : ResultSetTableModel(parent,
                  pTrackCollectionManager,
                  "mixxx.db.model.similar",
                  QStringLiteral("similar_results"),
                  QStringLiteral("similar_view"),
                  {{LIBRARYTABLE_SIMILARITY_RANK,
                           QStringLiteral("INTEGER"),
                           ColumnCache::COLUMN_LIBRARYTABLE_SIMILARITY_RANK,
                           TrackModel::SortColumnId::SimilarityRank},
                          {LIBRARYTABLE_SIMILARITY,
                                  QStringLiteral("REAL"),
                                  ColumnCache::COLUMN_LIBRARYTABLE_SIMILARITY,
                                  TrackModel::SortColumnId::Similarity}}) {
    setDefaultSort(fieldIndex(ColumnCache::COLUMN_LIBRARYTABLE_SIMILARITY_RANK),
            Qt::AscendingOrder);
    setSort(defaultSortColumn(), defaultSortOrder());
}

void SimilarTableModel::setResults(
        const QList<SimilarityIndex::Neighbour>& results, TrackId seedTrackId) {
    // Rank 1 = highest score. Fixed at query time: it stays with the track when the
    // view is re-sorted or filtered. Ranked here rather than trusting the caller's order.
    QList<SimilarityIndex::Neighbour> ranked = results;
    std::stable_sort(ranked.begin(),
            ranked.end(),
            [](const SimilarityIndex::Neighbour& lhs, const SimilarityIndex::Neighbour& rhs) {
                return lhs.score > rhs.score;
            });
    QList<QVariantList> rows;
    // The seed itself on top as rank 0 (Andy, 2026-09-23), so it is clear what the
    // list is similar *to*. Similarity 1.0 by definition.
    if (seedTrackId.isValid()) {
        ranked.erase(std::remove_if(ranked.begin(),
                             ranked.end(),
                             [seedTrackId](const SimilarityIndex::Neighbour& result) {
                                 return result.trackId == seedTrackId;
                             }),
                ranked.end());
        rows.append({seedTrackId.toVariant(), 0, 1.0});
    }
    int rank = 0;
    for (const auto& result : std::as_const(ranked)) {
        rows.append({result.trackId.toVariant(), ++rank, result.score});
    }
    // By rank rather than by score: a duplicate file scores 1.0 too and could
    // otherwise sit above the seed.
    replaceResults(rows, ColumnCache::COLUMN_LIBRARYTABLE_SIMILARITY_RANK, Qt::AscendingOrder);
}
