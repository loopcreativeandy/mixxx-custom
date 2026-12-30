#pragma once

#include <QHash>
#include <QList>
#include <QSet>
#include <QSqlDatabase>
#include <QString>
#include <QStringList>

#include "library/relocatedtrack.h"
#include "track/trackid.h"

/// andy-custom CP235 (external drive, step 2): a stem is one track, whether its file
/// is on the laptop or on the external drive. What identifies it is the place it has
/// (or would have) in the music folder on the laptop, the drive mirrors that folder.
/// The file on the laptop wins, then the one on the drive. With neither within reach
/// the track is hidden, never deleted: cues, grid, tags and playlists stay.
namespace mixxx::drivestems {

/// A folder on the laptop and the same folder on the drive.
struct FolderPair {
    QString localDir;
    QString driveDir;
};

/// Finds out which music folders the folder on the drive mirrors: it contains
/// folders with their names, or is one of them, or is a subfolder of one of them,
/// or has the same subfolders. Empty if nothing fits.
QList<FolderPair> pairFolders(const QStringList& musicDirs, const QString& driveMusicPath);

/// A stem file on the drive.
struct Stem {
    /// Where it is (or would be) on the laptop.
    QString localPath;
    QString drivePath;
};

struct Drive {
    /// Plugged in and in use.
    bool isThere = false;
    QList<FolderPair> folders;
    /// By pathKey(localPath).
    QHash<QString, Stem> stems;
};

QString pathKey(const QString& path);

/// Lists the stems on the drive. Slow, not for the GUI thread. musicPath empty = no drive.
Drive readDrive(const QStringList& musicDirs, const QString& musicPath);

struct FollowedMoves {
    int numMoved = 0;
    /// Write-protected drive, file in use: tried again next time.
    int numFailed = 0;
};

/// CP249: a stem that is on the laptop and on the drive, and was moved or renamed on the
/// laptop only (by Andy, or by Ctrl+B because it was moved on the box). The copy on the
/// drive goes to the same new place, nothing there is overwritten. Works by comparing
/// the files, so it doesn't matter whether the drive was plugged in at that time.
/// A copy that can't be moved is taken out of `pDrive`: the laptop has that stem, it must
/// not become a second track. Call before resolve(). Slow, not for the GUI thread.
FollowedMoves followMovesOnLaptop(const QSqlDatabase& database, Drive* pDrive);

struct Changes {
    /// Tracks with a new location.
    QList<RelocatedTrack> relocated;
    /// Tracks that were shown or hidden.
    QSet<TrackId> updated;
    /// On the drive only and not in the library yet.
    QList<Stem> newStems;
    int numShown = 0;
    int numHidden = 0;

    bool isEmpty() const {
        return relocated.isEmpty() && updated.isEmpty();
    }
};

/// Our own table: which rows of track_locations are on the drive.
bool ensureTable(const QSqlDatabase& database);

/// For the WHERE part of a query on `library`: leaves out stems that are only
/// hidden because the drive isn't in use.
QString notHiddenCondition();

/// Points every stem to the file that is within reach and shows / hides it.
/// Runs its own transaction. tracksInUse are never merged into another one.
Changes resolve(const QSqlDatabase& database,
        const Drive& drive,
        const QSet<TrackId>& tracksInUse = {});

/// The stem has just been added to the library with its location on the drive.
bool rememberNewStem(const QSqlDatabase& database, const Stem& stem);

/// CP237, SQL for queries with track_locations in them: the place a track has on the
/// laptop. For a stem that is only on the drive the place it would have there.
/// The box and everything that is remembered by path know a stem by this one.
QString laptopPathColumn();

/// CP237, for the WHERE part: hidden because the drive isn't in use.
QString awayCondition();

/// CP237, for the WHERE part: the file is within reach, or it is only hidden because
/// the drive isn't in use. A lost file is neither.
QString hereOrAwayCondition();

/// CP237: like laptopPathColumn() for one file.
QString laptopPathOf(const QSqlDatabase& database, const QString& location);

/// CP237: the stems that are only on the drive, also while it is away, by
/// pathKey(place on the laptop).
QHash<QString, TrackId> stemsOnlyOnDrive(const QSqlDatabase& database);

/// Nothing of his would be lost with this track: no hotcues, playlists, crates, plays or
/// rating. Faded markers that Mixxx or the box suggested don't count.
bool isUntouched(const QSqlDatabase& database, TrackId trackId);

/// The music folder on the laptop has moved.
bool relocateLocalDirectory(const QSqlDatabase& database,
        const QString& oldDir,
        const QString& newDir);

} // namespace mixxx::drivestems
