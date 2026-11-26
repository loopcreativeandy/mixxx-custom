#include "library/trackset/resultsettablemodel.h"

#include <QSqlQuery>

#include "library/dao/trackschema.h"
#include "library/queryutil.h"
#include "library/trackcollection.h"
#include "library/trackcollectionmanager.h"
#include "moc_resultsettablemodel.cpp"

ResultSetTableModel::ResultSetTableModel(QObject* parent,
        TrackCollectionManager* pTrackCollectionManager,
        const char* settingsNamespace,
        const QString& tableName,
        const QString& viewName,
        const QList<ExtraColumn>& extraColumns)
        : LibraryTableModel(parent,
                  pTrackCollectionManager,
                  // Own settings name, so the column layout and sort order of this view
                  // are saved separately and existing library/playlist headers are left
                  // exactly as they are.
                  settingsNamespace),
          m_tableName(tableName),
          m_viewName(viewName),
          m_extraColumns(extraColumns) {
    setupResultTable();
}

void ResultSetTableModel::setupResultTable() {
    QSqlQuery query(m_database);
    QStringList tableColumnDefs;
    tableColumnDefs << LIBRARYTABLE_ID + QStringLiteral(" INTEGER PRIMARY KEY");
    for (const auto& extra : m_extraColumns) {
        tableColumnDefs << extra.name + QChar(' ') + extra.sqlType;
    }
    // Session-local, so nothing is added to the database file.
    if (!query.exec(QStringLiteral("CREATE TEMP TABLE IF NOT EXISTS ") + m_tableName +
                QStringLiteral("(") + tableColumnDefs.join(QStringLiteral(", ")) +
                QStringLiteral(")"))) {
        LOG_FAILED_QUERY(query);
    }

    QStringList columns;
    QStringList tableColumns;
    columns << m_tableName + QStringLiteral(".") + LIBRARYTABLE_ID;
    tableColumns << LIBRARYTABLE_ID;
    for (const auto& extra : m_extraColumns) {
        columns << m_tableName + QStringLiteral(".") + extra.name;
        tableColumns << extra.name;
    }
    columns << QStringLiteral("'' AS ") + LIBRARYTABLE_PREVIEW
            << LIBRARYTABLE_COVERART_DIGEST + QStringLiteral(" AS ") + LIBRARYTABLE_COVERART;
    tableColumns << LIBRARYTABLE_PREVIEW << LIBRARYTABLE_COVERART;

    if (!query.exec(QStringLiteral("CREATE TEMPORARY VIEW IF NOT EXISTS ") + m_viewName +
                QStringLiteral(" AS SELECT ") + columns.join(QChar(',')) +
                QStringLiteral(" FROM library "
                               "INNER JOIN track_locations "
                               "ON library.location = track_locations.id "
                               "INNER JOIN ") +
                m_tableName + QStringLiteral(" ON ") + m_tableName +
                QStringLiteral(".") + LIBRARYTABLE_ID +
                QStringLiteral(" = library.id "
                               "WHERE library.mixxx_deleted = 0 "
                               "AND track_locations.fs_deleted = 0"))) {
        LOG_FAILED_QUERY(query);
    }

    setTable(m_viewName,
            LIBRARYTABLE_ID,
            tableColumns,
            m_pTrackCollectionManager->internalCollection()->getTrackSource());
    setSearch(QString());
}

void ResultSetTableModel::replaceResults(const QList<QVariantList>& rows,
        ColumnCache::Column sortColumn,
        Qt::SortOrder sortOrder) {
    QSqlQuery query(m_database);
    if (!query.exec(QStringLiteral("DELETE FROM ") + m_tableName)) {
        LOG_FAILED_QUERY(query);
        return;
    }
    if (!rows.isEmpty()) {
        QStringList names{LIBRARYTABLE_ID};
        QStringList placeholders{QStringLiteral("?")};
        for (const auto& extra : m_extraColumns) {
            names << extra.name;
            placeholders << QStringLiteral("?");
        }
        query.prepare(QStringLiteral("INSERT INTO ") + m_tableName + QStringLiteral(" (") +
                names.join(QStringLiteral(", ")) + QStringLiteral(") VALUES (") +
                placeholders.join(QStringLiteral(", ")) + QStringLiteral(")"));
        for (const QVariantList& row : rows) {
            VERIFY_OR_DEBUG_ASSERT(row.size() == names.size()) {
                continue;
            }
            for (int i = 0; i < row.size(); ++i) {
                // Bind numbers as numbers: a REAL column sorts numerically, a text
                // one would sort "0.9" after "0.85".
                query.bindValue(i, row.at(i));
            }
            if (!query.exec()) {
                LOG_FAILED_QUERY(query);
            }
        }
    }
    // Opening the view starts unfiltered; the search bar then filters within the hits.
    setSearch(QString());
    setSort(fieldIndex(sortColumn), sortOrder);
    select();
}

TrackModel::Capabilities ResultSetTableModel::getCapabilities() const {
    return LibraryTableModel::getCapabilities() & ~Capabilities(Capability::ReceiveDrops);
}

void ResultSetTableModel::initSortColumnMapping() {
    BaseSqlTableModel::initSortColumnMapping();
    for (const auto& extra : m_extraColumns) {
        const int column = fieldIndex(extra.column);
        m_columnIndexBySortColumnId[static_cast<int>(extra.sortColumnId)] = column;
        // The base class builds the reverse map before we get here, so this side of
        // the mapping has to be added too - otherwise clicking the header would report
        // an unknown sort column and the saved sort order could not be restored.
        if (column >= 0) {
            m_sortColumnIdByColumnIndex.insert(column, extra.sortColumnId);
        }
    }
}
