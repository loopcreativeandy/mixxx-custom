#pragma once

#include <QByteArray>
#include <QObject>
#include <QString>

#include "preferences/usersettings.h"
#include "track/lyricwords.h"
#include "track/track_decl.h"

class SidecarPathMatcher;
class TrackCollectionManager;

/// Gives a song its sung words when it is loaded to a deck (andy-custom, CP242; Andy:
/// "a feature where the lyrics are actually written next to the waveform").
///
/// Read from the table `word_times` in lyrics.sqlite, the file of the lyrics search
/// (see LyricsIndex), in a worker thread. A stem has no entry of its own: it gets the
/// words of its original, moved by the delay between the two files.
class LyricWordsLoader : public QObject {
    Q_OBJECT
  public:
    LyricWordsLoader(UserSettingsPointer pConfig,
            TrackCollectionManager* pTrackCollectionManager,
            QObject* pParent = nullptr);

    /// What has to be added to the times in the file.
    struct Shift {
        /// Use the delay the box measured for the stem file (nothing measured here yet).
        bool useStemDelta = false;
        /// Stem later than its original, as measured by Mixxx.
        double stemSeconds = 0.0;
    };

    /// Where to look for the words of a song.
    struct Source {
        QString location; // of the original; empty = none known
        Shift shift;
    };
    Source sourceFor(const Track& track) const;

    void load(const TrackPointer& pTrack);

    // --- Pure helpers, public for the tests.

    /// The row of the song at `location` in the file, -1 = none. TimedLyrics asks here too.
    static int rowFor(const SidecarPathMatcher& paths, const QString& location);

    /// nullptr = no words for this song.
    static LyricWordsPointer read(const QString& filePath, const Source& source);
    static LyricWordsPointer parse(const QByteArray& json, double shiftSeconds, bool heard);

  public slots:
    void slotTrackChanged(const QString& group, TrackPointer pNewTrack, TrackPointer pOldTrack);

  private:
    const UserSettingsPointer m_pConfig;
    TrackCollectionManager* const m_pTrackCollectionManager;
};
