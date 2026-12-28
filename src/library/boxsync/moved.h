#pragma once

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QSqlDatabase>
#include <QString>
#include <QStringList>

#include "track/trackid.h"

// andy-custom CP239 (IDEA-49, Andy: "if you move something on the box, then Ctrl+B would
// sync that too"): a file that was moved or renamed on the box is moved here as well,
// after his yes, instead of being loaded again. The track keeps its row, so cues, beat
// grid, playlists and play history stay.
namespace boxsync {

/// A file the box has at another place than this computer.
struct MovedFile {
    QString oldRelpath;
    QString newRelpath;
    QString oldPath; // on this computer
    QString newPath;
    QString name;    // "Artist - Title" for the lists
    qint64 size = 0; // on the box
    qint64 rev = 0;  // of the box's file row
    QList<QByteArray> hashes; // audio hash on the box, now and before it was replaced
    /// The file is moved already, only the track still has the old place (Mixxx was
    /// closed in between, or it was moved by hand).
    bool trackOnly = false;
};

/// The files of the changed songs that are not here at the box's path, but at one they had
/// on the box before ("old_paths"). Reads no audio. pAtBothPlaces: names of songs that are
/// here at both places, nothing is moved over them.
QList<MovedFile> movedCandidates(const QSqlDatabase& db,
        const QList<QJsonObject>& songs,
        const QString& libraryRoot,
        QStringList* pAtBothPlaces);

/// The track of a path, hidden ones too. Invalid = none.
TrackId trackAt(const QSqlDatabase& db, const QString& path);

/// Of those, the ones that really are the box's file: same size, or the same audio (the
/// box writes tags into its MP3s, so the size may differ). Runs in a worker thread.
QList<MovedFile> sameFileHere(const QList<MovedFile>& candidates);

struct MoveResult {
    bool moved = false;
    QString problem;       // why not
    TrackId trackId;       // invalid = the file isn't in the library
    QString oldLocation;   // of the track, as Mixxx writes it
    QString newLocation;
};

/// Moves the file and points its track to the new place. Never overwrites anything. If the
/// database step fails, the file goes back.
MoveResult moveFile(const QSqlDatabase& db, const MovedFile& file);

/// What Mixxx remembers by path (BPM / key as last sent, tags of the laptop's MP3s, edits
/// not sent yet) goes along with the files. Without it they would count as new songs.
bool moveRememberedPaths(const QString& settingsPath,
        const QList<MovedFile>& files,
        const QList<MoveResult>& results);

} // namespace boxsync
