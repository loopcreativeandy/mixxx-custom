#pragma once

#include <QDate>
#include <QHash>
#include <QList>
#include <QSet>
#include <QSqlDatabase>
#include <QString>

#include "track/trackid.h"

/// andy-custom CP197 (M4): practice plays in the History + "Plays this year".
///
/// Practice mode ([Library],history_practice_mode) still writes the track to
/// the History, so Andy sees what he just played after a restart, but the play
/// count and last-played date stay untouched. The History entries made in
/// practice mode are remembered in our own table (official Mixxx tables are
/// never changed):
///
///   andy_practice_plays(playlist_track_id INTEGER NOT NULL,
///                       track_id INTEGER NOT NULL,
///                       pl_datetime_added TEXT)
///
/// An entry is matched on all three fields, so a PlaylistTracks id that SQLite
/// re-uses after a deletion never inherits the practice mark (no PRIMARY KEY on
/// purpose, see the andy_migrations lesson).
///
/// "Plays this year" is computed live from the History while the column is
/// shown: a song counts at most once per day (the day starts at 06:00, so a
/// night gig across midnight is one day), practice entries are left out, and
/// a stem and its original add up (same file base name, the reliable pair
/// signal - see stemoriginal::findCounterpartTrackId()).
namespace mixxx {
namespace practiceplays {

/// CREATE TABLE IF NOT EXISTS andy_practice_plays. Idempotent.
bool ensureTable(const QSqlDatabase& database);

/// Mark the newest History entry of `trackId` in `playlistId` as a practice
/// play. Call right after appending it. Returns false if no entry was found.
bool markNewestEntryAsPractice(
        const QSqlDatabase& database, int playlistId, TrackId trackId);

/// SQL condition that is true for PlaylistTracks rows that are NOT practice
/// plays. `alias` is the PlaylistTracks table name or alias used in the query.
QString notPracticeCondition(const QString& alias = QStringLiteral("PlaylistTracks"));

/// Positions (PlaylistTracks.position) of the practice entries in a playlist.
QSet<int> practicePositions(const QSqlDatabase& database, int playlistId);

/// Song key used to add up a stem and its original: the lower-cased file base
/// name ("…/Artist - Title.stem.m4a" and "…/Artist - Title.mp3" -> "artist - title").
QString songKey(const QString& location);

/// The "day" a History timestamp belongs to: local time minus 6 hours.
/// `utcTimestamp` is the stored pl_datetime_added (UTC, "yyyy-MM-dd hh:mm:ss").
QDate playDay(const QString& utcTimestamp);

/// The play year right now (same 06:00 day boundary).
int currentPlayYear();

struct HistoryPlay {
    QString location;
    QString utcTimestamp;
};

/// Pure: number of distinct days per song key within `year`.
QHash<QString, int> countPlaysPerSong(const QList<HistoryPlay>& plays, int year);

/// Install the SQLite function andy_plays_this_year(location) -> integer on
/// `database`'s connection (same numbers as PlaysThisYear::playsFor), so the
/// library view can SORT by the column. Returns false when this build has no
/// direct SQLite access (LOCALECOMPARE off) - the column then stays unsortable.
bool installSqlFunction(const QSqlDatabase& database);

/// Cached "plays this year" lookup for the library column. The first call (or
/// the first after invalidate() / a new year) runs one History query.
class PlaysThisYear {
  public:
    static int playsFor(const QSqlDatabase& database, const QString& location);
    /// History changed - the next lookup re-reads it.
    static void invalidate();
    /// Load the History rows (non-practice) that can fall into `year`.
    /// Read-only (safe inside the SQL function below).
    static QList<HistoryPlay> loadHistoryPlays(const QSqlDatabase& database, int year);

  private:
    static void refresh(const QSqlDatabase& database);
    static QHash<QString, int> s_playsBySong;
    static int s_year;
    static bool s_valid;
};

} // namespace practiceplays
} // namespace mixxx
