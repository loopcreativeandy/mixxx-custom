#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>

class TrackCollectionManager;

// andy-custom CP196 (Andy 2026-12-09, NOTES_PLAN_2026-12-09.md M3): what Ctrl+B takes
// from the box besides tags/songs/side files.
//  - Clawy's playlist queue (box /api/playlists) → "Incoming/🦞 <name>" playlists. One
//    direction only. A playlist sent again replaces the contents of the one Ctrl+B made
//    before (tracked by id in the own table andy_incoming_playlists, no change to Mixxx's
//    tables); his own playlists are never touched.
//  - The controller pair on the share (box /api/controller): a newer version is offered
//    with a tick box; installing backs up his current files first.
namespace boxsync {

struct IncomingPlaylist {
    qint64 id = 0; // the box's queue id (reported back as delivered)
    QString name;  // without the 🦞 and the folder
    QStringList relpaths;
    qint64 rev = 0; // newest box revision among its songs (0 = older box server)
};

/// The /api/playlists answer; entries without an id or name are dropped.
QList<IncomingPlaylist> parseIncomingPlaylists(const QJsonObject& answer);

/// "Incoming/🦞 <name>" — CP40 folder convention ("Folder/Playlist"); '/' in the box name
/// becomes '-', a leading 🦞 is not doubled.
QString incomingPlaylistName(const QString& boxName);

struct IncomingImport {
    QList<qint64> delivered;  // queue ids handled (incl. locked ones: kept as they are)
    QStringList created;      // playlist names
    QStringList replaced;     // playlist names
    QStringList locked;       // ours, but locked by Andy → contents left alone
    QStringList waiting;      // box names still queued: their songs are not here yet
    int missingTracks = 0;    // relpaths with no file on this computer
    QString problem;          // the own table could not be used → nothing imported
};

/// Audit 2026-12-24: a playlist stays queued on the box (untouched here, not delivered)
/// while the next sync still brings one of its missing songs: the song was offered and
/// not loaded this time (`notLoadedPaths`, local paths), or the box got it after this
/// sync's list (`syncedRev`). Also when none of its songs is here, so an update can't
/// empty a playlist. A missing song that no sync will bring any more is left out.
/// `oldPlaces`: songs that are here at another place than on the box (pathKey of the box's
/// path -> path here).
IncomingImport importIncomingPlaylists(TrackCollectionManager* pTrackCollectionManager,
        const QString& libraryRoot,
        const QList<IncomingPlaylist>& playlists,
        const QSet<QString>& notLoadedPaths,
        qint64 syncedRev,
        const QHash<QString, QString>& oldPlaces);

/// The "using version vNN" number the controller script prints at init; -1 if none.
int controllerVersionOf(const QByteArray& script);

/// Names the box may hand out: plain file names, *.midi.xml or *.js.
bool isSafeControllerFileName(const QString& name);

/// Backs up the current files of the same names to <dir>/andy_backup/<name>.v<old>-<time>.bak
/// (".bak": Mixxx's mapping list never shows them), then writes the new ones — XML first,
/// script last. Returns the written paths; empty + *pError on failure (each file is
/// replaced atomically, so a failed write keeps that file's old version).
QStringList installControllerFiles(const QString& mappingsDir,
        const QHash<QString, QByteArray>& files,
        int oldVersion,
        const QDateTime& time,
        QString* pError);

} // namespace boxsync
