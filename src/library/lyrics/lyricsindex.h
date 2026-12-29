#pragma once

#include <QDateTime>
#include <QElapsedTimer>
#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>
#include <string>
#include <vector>

#include "library/sidecar/sidecarpathmatcher.h"
#include "preferences/usersettings.h"
#include "track/trackid.h"

class TrackCollectionManager;

/// Lyrics search over an external lyrics file (andy-custom, CP148).
///
/// `lyrics.sqlite` is built on the box from the lyrics index (music-tools/lyrics) and
/// pulled next to the music by the box sync, like similarity.sqlite. It is opened
/// read-only and never becomes part of mixxxdb.sqlite (Andy runs official Mixxx on the
/// same database, so no schema change).
///
/// Matching is deliberately loose (Andy, 2026-11-26: "as long as I'm near" must find
/// "as long as you're near"), and it widens by itself instead of returning nothing:
///   1. exact phrase (after folding case, accents, punctuation, 'm/'re/'s… endings) → 100
///   2. fuzzy phrase: fewest character edits that turn the query into any stretch of the
///      song (may cross line breaks) → 100 * (1 - edits / query length), up to 99
///   3. word overlap: share of the query's words found within 3 consecutive lines,
///      order-free → up to kWordTierMax
/// A song's score is the best of the three; the matched line(s) come with it.
/// Every song's lines are scanned per query, no index (a few ms for a DJ library).
class LyricsIndex {
  public:
    using LibraryTrack = SidecarPathMatcher::LibraryTrack;

    /// Highest score the word-overlap tier can give, so a song where only the words
    /// appear never outranks a real phrase match.
    static constexpr double kWordTierMax = 69.0;

    struct Hit {
        TrackId trackId;
        /// 0-100, see the class comment.
        double score = 0.0;
        /// The matched line(s) as written, joined by " / ".
        QString line;
        /// The lyrics were heard by speech recognition (src = whisper) and may hold
        /// wrong words.
        bool heard = false;
    };

    struct Status {
        bool loaded = false;
        QString filePath;
        QString error;
        QString builtAt;
        int songCount = 0;
        int heardCount = 0;
        int libraryTrackCount = 0;
        int matchedCount = 0;
    };

    /// One song after folding - public for the tests.
    struct Song {
        QStringList lines;
        bool heard = false;
        /// All lines folded and joined by single spaces.
        std::string text;
        /// Offset of each line's first character in `text`.
        std::vector<int> lineStarts;
        /// Folded words per line.
        std::vector<std::vector<std::string>> lineWords;
    };

    explicit LyricsIndex(UserSettingsPointer pConfig);

    /// Lowest Match shown: `[Lyrics] min_score`, default 70.
    double minScore() const;
    /// Fewest results shown even below minScore(): `[Lyrics] min_results`, default 15.
    int minResults() const;
    /// Most results shown: `[Lyrics] max_results`, default 300.
    int maxResults() const;

    /// Every matching library track, best first: all at or above minScore(), at least
    /// minResults() (if anything matched at all), at most maxResults(). Songs that
    /// share no word and no near-phrase with the query never appear.
    QList<Hit> search(const QString& query);

    Status status();
    /// Re-read the file on next use. Also happens by itself when the file changes.
    void invalidate();

    /// Where lyrics.sqlite is (also for LyricWordsLoader); empty = no music folder.
    static QString findFile(const UserSettingsPointer& pConfig,
            TrackCollectionManager* pTrackCollectionManager);

    // --- Pure helpers, public for the tests.

    /// Lower-case ASCII words separated by single spaces: accents stripped, ß → ss,
    /// apostrophe endings ('m 're 's 'll 've 'd) dropped, everything else that is not a
    /// letter or digit becomes a space.
    static std::string fold(const QString& text);
    static Song makeSong(const QStringList& lines, bool heard);
    /// Fewest edits (insert/delete/substitute) turning `pattern` into some substring of
    /// `text`, and the end offset (exclusive) of that substring.
    static int bestSubstringDistance(const std::string& pattern,
            const std::string& text,
            int* pEnd = nullptr);
    /// Score of one song for one query, and the line(s) that produced it.
    static double scoreSong(const Song& song,
            const std::string& foldedQuery,
            QString* pLine = nullptr);

    // --- Seams for testing.
    bool openForTesting(const QString& filePath);
    void setLibraryTracksForTesting(const QList<LibraryTrack>& tracks);

    void setTrackCollectionManager(TrackCollectionManager* pTrackCollectionManager) {
        m_pTrackCollectionManager = pTrackCollectionManager;
    }

  private:
    bool ensureLoaded();
    void ensureLibraryMapping();
    bool load(const QString& filePath);

    const UserSettingsPointer m_pConfig;
    TrackCollectionManager* m_pTrackCollectionManager;

    bool m_loadAttempted;
    bool m_loaded;
    bool m_useTestLibrary;
    QString m_filePath;
    QDateTime m_fileModified;
    QString m_error;
    QString m_builtAt;

    std::vector<Song> m_songs;
    SidecarPathMatcher m_paths;

    QElapsedTimer m_mappingAge;
    bool m_mappingValid;
    QList<QList<TrackId>> m_trackIdsByRow;
    int m_libraryTrackCount;
    int m_matchedCount;
    QList<LibraryTrack> m_testLibraryTracks;
};
