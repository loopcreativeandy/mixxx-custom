#pragma once

#include <QList>

#include "library/lyrics/lyricsindex.h"
#include "library/trackset/resultsettablemodel.h"

/// Track model behind the "Lyrics" sidebar item (andy-custom CP148): the hits of the
/// last lyrics search with their Match score (0-100) and the matched line(s).
class LyricsTableModel : public ResultSetTableModel {
    Q_OBJECT
  public:
    LyricsTableModel(QObject* parent, TrackCollectionManager* pTrackCollectionManager);
    ~LyricsTableModel() override = default;

    /// Marks lines heard by speech recognition (may hold wrong words).
    static QString displayLine(const LyricsIndex::Hit& hit);

    /// Replaces the result set and shows it best match first.
    void setResults(const QList<LyricsIndex::Hit>& hits);
};
