#pragma once

#include "library/trackset/tracksettablemodel.h"
#include "util/duration.h"

class PlaylistTableModel final : public TrackSetTableModel {
    Q_OBJECT

  public:
    PlaylistTableModel(QObject* parent,
            TrackCollectionManager* pTrackCollectionManager,
            const char* settingsNamespace,
            bool keepHiddenTracks = false);
    ~PlaylistTableModel() final = default;

    void selectPlaylist(int playlistId = -1 /* kInvalidPlaylistId */);
    int getPlaylist() const {
        return m_iPlaylistId;
    }

    bool appendTrack(TrackId trackId);
    void moveTrack(const QModelIndex& sourceIndex, const QModelIndex& destIndex) override;
    void removeTrack(const QModelIndex& index);
    void shuffleTracks(const QModelIndexList& shuffle, const QModelIndex& exclude);
    /// andy-custom: replace each entry in place with its stem/original
    /// counterpart (stem -> original, anything else -> stem). Entries with no
    /// counterpart in the library stay as they are. Returns the number of
    /// replaced entries.
    int replaceTracksWithCounterparts(const QModelIndexList& indices);

    bool isColumnInternal(int column) final;
    bool isColumnHiddenByDefault(int column) final;
    /// This function should only be used by AUTODJ
    void removeTracks(const QModelIndexList& indices) final;
    /// Returns the number of successful additions.
    int addTracksWithTrackIds(const QModelIndex& index,
            const QList<TrackId>& trackIds,
            int* pOutInsertionPos) final;
    bool isLocked() final;

    /// Get the total duration of all tracks referenced by the given model indices
    mixxx::Duration getTotalDuration(const QModelIndexList& indices);
    const QList<int> getSelectedPositions(const QModelIndexList& indices) const override;

    Capabilities getCapabilities() const final;

    QString modelKey(bool noSearch) const override;

    /// andy-custom CP197 (M4): History entries made in practice mode are shown
    /// greyed, with a "P" in front of the position.
    QVariant andyDataOverride(const QModelIndex& index, int role) const override;
    /// Re-read which entries of the shown History session are practice plays.
    void refreshPracticeMarks();

  private slots:
    void playlistsChanged(const QSet<int>& playlistIds);

  signals:
    void firstTrackChanged();

  private:
    void initSortColumnMapping() override;

    int m_iPlaylistId;
    bool m_keepHiddenTracks;
    QHash<int, QString> m_searchTexts;
    // Positions of practice entries (History sessions only, else empty).
    QSet<int> m_practicePositions;
};
