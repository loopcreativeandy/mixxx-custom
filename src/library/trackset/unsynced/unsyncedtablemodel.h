#pragma once

#include <QJsonObject>
#include <QList>

#include "library/trackset/resultsettablemodel.h"
#include "track/trackid.h"

/// Track model behind the "Unsynced" sidebar item (andy-custom CP152): the songs with
/// tag edits in the outbox that the box has not confirmed yet, with what is pending.
class UnsyncedTableModel : public ResultSetTableModel {
    Q_OBJECT
  public:
    UnsyncedTableModel(QObject* parent, TrackCollectionManager* pTrackCollectionManager);
    ~UnsyncedTableModel() override = default;

    /// "12-03 09:15  +Pop!, -Sad!, AAA261203, 77777" for a song's outbox entries
    /// (oldest first; time = the newest entry), so sorting the column sorts by time.
    static QString describeEdits(const QList<QJsonObject>& entries);

    /// One row per track: the track id and its describeEdits() text.
    void setResults(const QList<QPair<TrackId, QString>>& rows);
};
