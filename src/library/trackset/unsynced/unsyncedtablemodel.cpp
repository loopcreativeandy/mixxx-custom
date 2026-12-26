#include "library/trackset/unsynced/unsyncedtablemodel.h"

#include <QDateTime>
#include <QJsonArray>

#include "library/dao/trackschema.h"
#include "moc_unsyncedtablemodel.cpp"

UnsyncedTableModel::UnsyncedTableModel(QObject* parent,
        TrackCollectionManager* pTrackCollectionManager)
        : ResultSetTableModel(parent,
                  pTrackCollectionManager,
                  "mixxx.db.model.unsynced",
                  QStringLiteral("unsynced_results"),
                  QStringLiteral("unsynced_view"),
                  {{LIBRARYTABLE_UNSYNCED_EDIT,
                          QStringLiteral("TEXT"),
                          ColumnCache::COLUMN_LIBRARYTABLE_UNSYNCED_EDIT,
                          TrackModel::SortColumnId::UnsyncedEdit}}) {
    setDefaultSort(fieldIndex(ColumnCache::COLUMN_LIBRARYTABLE_UNSYNCED_EDIT),
            Qt::DescendingOrder);
    setSort(defaultSortColumn(), defaultSortOrder());
}

QString UnsyncedTableModel::describeEdits(const QList<QJsonObject>& entries) {
    QStringList parts;
    QString newest;
    for (const QJsonObject& entry : entries) {
        newest = std::max(newest, entry.value(QStringLiteral("time")).toString());
        const auto added = entry.value(QStringLiteral("add")).toArray();
        for (const auto& tag : added) {
            parts << QStringLiteral("+") + tag.toString();
        }
        const auto removed = entry.value(QStringLiteral("remove")).toArray();
        for (const auto& tag : removed) {
            parts << QStringLiteral("-") + tag.toString();
        }
        const QJsonObject rates = entry.value(QStringLiteral("rates")).toObject();
        for (auto it = rates.begin(); it != rates.end(); ++it) {
            parts << it.value().toString().repeated(3) + it.key();
        }
        const QString energy = entry.value(QStringLiteral("energy")).toString();
        if (!energy.isEmpty()) {
            parts << energy.repeated(5);
        }
        // BPM / key changes and approvals (boxsync::makeBpmKeyEntry)
        if (const QJsonValue bpm = entry.value(QStringLiteral("bpm")); bpm.isDouble()) {
            parts << QString::number(bpm.toDouble(), 'g', 5) + QStringLiteral(" BPM");
        }
        const QString key = entry.value(QStringLiteral("key")).toString();
        if (!key.isEmpty()) {
            parts << QStringLiteral("key ") + key;
        }
    }
    const QDateTime time = QDateTime::fromString(newest, QStringLiteral("yyyy-MM-ddTHH:mm:ss"));
    const QString when = time.isValid() ? time.toString(QStringLiteral("yy-MM-dd HH:mm")) : newest;
    return when + QStringLiteral("  ") + parts.join(QStringLiteral(", "));
}

void UnsyncedTableModel::setResults(const QList<QPair<TrackId, QString>>& rows) {
    QList<QVariantList> values;
    values.reserve(rows.size());
    for (const auto& row : rows) {
        values.append({row.first.toVariant(), row.second});
    }
    replaceResults(values, ColumnCache::COLUMN_LIBRARYTABLE_UNSYNCED_EDIT, Qt::DescendingOrder);
}
