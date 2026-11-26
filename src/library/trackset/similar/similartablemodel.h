#pragma once

#include <QList>

#include "library/similarity/similarityindex.h"
#include "library/trackset/resultsettablemodel.h"

/// Track model behind the "Similar" sidebar item (andy-custom). The result-set
/// machinery (temporary table + view, no rows in mixxxdb) is ResultSetTableModel's;
/// this adds the Rank and Similarity columns.
class SimilarTableModel : public ResultSetTableModel {
    Q_OBJECT
  public:
    SimilarTableModel(QObject* parent,
            TrackCollectionManager* pTrackCollectionManager);
    ~SimilarTableModel() override = default;

    /// Replaces the result set and re-selects, best match first. A valid
    /// `seedTrackId` is shown on top as rank 0 with similarity 1.0.
    void setResults(const QList<SimilarityIndex::Neighbour>& results,
            TrackId seedTrackId = TrackId());
};
