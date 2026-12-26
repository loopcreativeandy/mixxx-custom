#pragma once

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QSqlDatabase>
#include <QString>

#include "track/track_decl.h"

class AnalysisDao;

// andy-custom CP232 (Andy): a song whose audio was replaced on the box (better quality,
// fresh download) is offered here too, and swapped only after his yes. His cues, loops,
// beat grid, playlists and play count stay; waveform and gain are made new.
namespace boxsync {

/// relpath -> audio hash of the box version he said no to ("Keep mine").
using DeclinedVersions = QHash<QString, QString>;

/// A file on this computer whose audio the box replaced.
struct ReplacedSong {
    int fileId = 0;
    QString relpath;
    QString localPath;
    QString name;            // "Artist - Title" for the list
    QByteArray newHash;      // audio hash of the box version
    QList<QByteArray> oldHashes; // audio hashes of the box's earlier versions
    qint64 size = 0;
    qint64 songRev = 0;
    double boxSeconds = 0; // 0 = unknown
    int boxSampleRate = 0; // 0 = unknown
    // filled by olderVersionsHere():
    double secondsLonger = 0;     // box version minus the file here
    bool otherLength = false;     // cues may be off
    bool otherSampleRate = false; // cues and beat grid would be off: never offered
};

/// SHA-256 (hex) of the audio without its tag blocks, the same bytes as the box's
/// tagdb.audio_hash: MP3 without ID3v2 / ID3v1 / APE, FLAC without its metadata blocks,
/// anything else the whole file. `suffix` = the file type if `path` has another ending
/// (an unfinished download). Empty if the file can't be read.
QByteArray audioHash(const QString& path, const QString& suffix = QString());

/// The files of the changed songs that the box marks as replaced ("old_hashes"), exist
/// here and were not declined in this version. Reads no audio.
QList<ReplacedSong> replacedCandidates(const QList<QJsonObject>& songs,
        const QString& libraryRoot,
        const DeclinedVersions& declined);

/// Of those, the ones whose file here IS one of the box's earlier versions (compared by
/// audio hash): the new version already here, or audio the box never had, is left out.
/// Reads every candidate, so it runs in a worker thread.
QList<ReplacedSong> olderVersionsHere(const QList<ReplacedSong>& candidates);

/// Puts the finished download `part` in the place of `target`. The old file is moved
/// aside first and only deleted once the new one is there; whatever goes wrong, the old
/// file is back in its place. `part` must have the audio `expectedHash`.
bool swapAudioFile(const QString& part,
        const QString& target,
        const QByteArray& expectedHash,
        QString* pProblem);

/// Mixxx was closed in the middle of a swap: puts the old file back.
void recoverOldFile(const QString& target);

/// After the swap: old waveforms, gain (from the new file, else measured at the next
/// load), length / bitrate and the stored stem offset. Cues, beats, tags, rating and
/// play count are not touched. The caller saves the track.
void renewAfterSwap(const TrackPointer& pTrack, AnalysisDao& analysisDao, const QSqlDatabase& db);

/// The laptop tag scan (CP156) forgets the file, so the next scan only remembers its tags.
/// Otherwise the box's own tags in the new file would go up as changes made here.
bool forgetLaptopFile(const QString& settingsPath, const QString& relpath);

} // namespace boxsync
