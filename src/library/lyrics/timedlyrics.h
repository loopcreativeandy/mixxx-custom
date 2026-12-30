#pragma once

#include <QDateTime>
#include <QElapsedTimer>
#include <QHash>
#include <QList>
#include <QObject>
#include <QString>
#include <vector>

#include "library/sidecar/sidecarpathmatcher.h"
#include "preferences/usersettings.h"
#include "track/trackid.h"

class TrackCollectionManager;

/// Which songs show their words at the waveform (andy-custom, CP248; Andy: "a smart
/// playlist for all songs that have lyrics that I can use for displaying them with the
/// song, like with a waveform"), for the search words `lyrics:timed` / `lyrics:written`.
///
/// Reads the same table of lyrics.sqlite as LyricWordsLoader and finds a song in it the
/// same way, so the list and the waveform can't disagree. A stem counts when its original
/// does. Nothing is written, neither to that file nor to the Mixxx database.
class TimedLyrics : public QObject {
    Q_OBJECT
  public:
    enum class Rule {
        Timed,   ///< lyrics:timed   the waveform shows the words
        Written, ///< lyrics:written the same, but not words heard by speech recognition
    };

    /// Returns false (and leaves *pRule untouched) for an unknown argument.
    static bool parseRule(const QString& argument, Rule* pRule);

    TimedLyrics(UserSettingsPointer pConfig,
            TrackCollectionManager* pTrackCollectionManager,
            QObject* pParent = nullptr);
    ~TimedLyrics() override;

    /// nullptr before the library is there.
    static TimedLyrics* instance();

    /// All songs and stems for `rule`, by id. Looks for a newer file first.
    QList<TrackId> tracksMatching(Rule rule);

    /// One track, as of the last tracksMatching(): asked for every edited track right
    /// after a search, so it must not read anything.
    bool matches(Rule rule, TrackId trackId);

  private:
    void refresh();
    void readFile(const QString& filePath);
    void mapLibrary();

    const UserSettingsPointer m_pConfig;
    TrackCollectionManager* const m_pTrackCollectionManager;

    // The file.
    struct Entry {
        bool hasWords = false;
        bool heard = false;
    };
    QString m_filePath;
    QDateTime m_fileModified;
    qint64 m_fileSize = -1;
    SidecarPathMatcher m_paths;
    std::vector<Entry> m_entries; // by row of m_paths

    // The library: track -> heard by speech recognition.
    QHash<TrackId, bool> m_heardByTrack;
    QElapsedTimer m_mappingAge; // invalid = not mapped yet
};
