#pragma once

#include <QList>
#include <QString>
#include <QVariantList>

#include "library/columncache.h"
#include "library/librarytablemodel.h"
#include "library/trackmodel.h"

/// Track model over a query result: the plain library model over a view that is joined
/// against a temporary table holding the current result set (andy-custom; the Similar
/// view's model since CP95, shared with the Lyrics view since CP148).
///
/// That single join does three jobs: it restricts the view to the hits, it carries
/// per-hit values (score, rank, matched line) as real columns so the header can sort on
/// them, and it needs no rows in any persistent table - the temporary objects live and
/// die with the database connection, so mixxxdb.sqlite is not modified at all.
class ResultSetTableModel : public LibraryTableModel {
    Q_OBJECT
  public:
    /// A per-hit column of the temporary table.
    struct ExtraColumn {
        QString name;    // LIBRARYTABLE_* constant
        QString sqlType; // REAL sorts numerically, TEXT alphabetically
        ColumnCache::Column column;
        TrackModel::SortColumnId sortColumnId;
    };

    ResultSetTableModel(QObject* parent,
            TrackCollectionManager* pTrackCollectionManager,
            const char* settingsNamespace,
            const QString& tableName,
            const QString& viewName,
            const QList<ExtraColumn>& extraColumns);
    ~ResultSetTableModel() override = default;

    /// Like the library, minus ReceiveDrops: membership comes from a query, so tracks
    /// cannot be dropped in here.
    TrackModel::Capabilities getCapabilities() const override;

  protected:
    void initSortColumnMapping() override;

    /// Replaces the result set. Each row is the track id followed by one value per
    /// extra column, in the constructor's order. Then shows it unfiltered, sorted by
    /// `sortColumn`.
    void replaceResults(const QList<QVariantList>& rows,
            ColumnCache::Column sortColumn,
            Qt::SortOrder sortOrder);

  private:
    /// Creates the temporary table and the view over it, then hands both to the base
    /// class. Called from our own constructor, not from the base one.
    void setupResultTable();

    const QString m_tableName;
    const QString m_viewName;
    const QList<ExtraColumn> m_extraColumns;
};
