#include "library/boxsync/replaced.h"

#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QObject>
#include <algorithm>
#include <cmath>

#include "library/boxsync/boxsync.h"
#include "library/dao/analysisdao.h"
#include "library/stempairfollower.h"
#include "sources/soundsourceproxy.h"
#include "track/track.h"
#include "track/trackmetadata.h"
#include "util/fileaccess.h"
#include "util/fileinfo.h"
#include "util/logger.h"

namespace {

const mixxx::Logger kLogger("BoxSyncReplaced");

/// Not an audio ending: neither the library scan nor the upload check sees it.
const QString kOldSuffix = QStringLiteral(".boxsync-old");

/// The box doesn't count an MP3's encoder silence (up to about 0.08 s), TagLib does.
constexpr double kSameLengthSeconds = 0.15;

struct Span {
    qint64 start = 0;
    qint64 end = 0;
};

Span mp3AudioSpan(QFile* pFile) {
    Span span{0, pFile->size()};
    while (pFile->seek(span.start)) { // one or more ID3v2 blocks at the front
        const QByteArray h = pFile->read(10);
        if (h.size() != 10 || !h.startsWith("ID3")) {
            break;
        }
        const auto at = [&h](int i) {
            return static_cast<qint64>(static_cast<unsigned char>(h.at(i)));
        };
        const qint64 size = (at(6) << 21) | (at(7) << 14) | (at(8) << 7) | at(9);
        span.start += 10 + size + ((at(5) & 0x10) != 0 ? 10 : 0);
    }
    if (pFile->seek(std::max<qint64>(0, span.end - 128)) && pFile->read(3) == "TAG") {
        span.end -= 128; // ID3v1
    }
    if (span.end >= 32 && pFile->seek(span.end - 32)) { // APEv2 footer
        const QByteArray footer = pFile->read(32);
        if (footer.size() == 32 && footer.startsWith("APETAGEX")) {
            const auto le32 = [&footer](int i) {
                quint32 value = 0;
                for (int k = 3; k >= 0; --k) {
                    value = (value << 8) | static_cast<unsigned char>(footer.at(i + k));
                }
                return value;
            };
            span.end -= static_cast<qint64>(le32(12)) + ((le32(20) & 0x80000000U) != 0 ? 32 : 0);
        }
    }
    return span;
}

Span flacAudioSpan(QFile* pFile) {
    const Span whole{0, pFile->size()};
    if (pFile->read(4) != "fLaC") {
        return whole;
    }
    qint64 pos = 4;
    while (true) {
        const QByteArray h = pFile->read(4);
        if (h.size() < 4) {
            return whole;
        }
        const auto at = [&h](int i) {
            return static_cast<qint64>(static_cast<unsigned char>(h.at(i)));
        };
        pos += 4 + ((at(1) << 16) | (at(2) << 8) | at(3));
        if (!pFile->seek(pos)) {
            return whole;
        }
        if ((at(0) & 0x80) != 0) {
            return {pos, whole.end};
        }
    }
}

/// Tags + length of a file, without touching any track.
bool readFile(const QString& path, mixxx::TrackMetadata* pMetadata) {
    return SoundSourceProxy::importTrackMetadataAndCoverImageFromFile(
                   mixxx::FileAccess(mixxx::FileInfo(path)), pMetadata, nullptr, false)
                   .first == mixxx::MetadataSource::ImportResult::Succeeded;
}

} // namespace

namespace boxsync {

QByteArray audioHash(const QString& path, const QString& suffix) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    const QString type = (suffix.isEmpty() ? QFileInfo(path).suffix() : suffix).toLower();
    Span span{0, file.size()};
    if (type == QStringLiteral("mp3")) {
        span = mp3AudioSpan(&file);
    } else if (type == QStringLiteral("flac")) {
        span = flacAudioSpan(&file);
    }
    QCryptographicHash hash(QCryptographicHash::Sha256);
    qint64 left = span.end - span.start;
    if (left > 0 && !file.seek(span.start)) {
        return {};
    }
    while (left > 0) {
        const QByteArray data = file.read(std::min<qint64>(left, 1 << 20));
        if (data.isEmpty()) {
            if (file.error() != QFileDevice::NoError) {
                return {};
            }
            break;
        }
        hash.addData(data);
        left -= data.size();
    }
    return hash.result().toHex();
}

QList<ReplacedSong> replacedCandidates(const QList<QJsonObject>& songs,
        const QString& libraryRoot,
        const DeclinedVersions& declined) {
    QList<ReplacedSong> out;
    for (const QJsonObject& song : songs) {
        const QString artist = song.value(QStringLiteral("artist")).toString().trimmed();
        const QString title = song.value(QStringLiteral("title")).toString().trimmed();
        const auto files = song.value(QStringLiteral("files")).toArray();
        for (const auto& value : files) {
            const QJsonObject file = value.toObject();
            const auto oldHashes = file.value(QStringLiteral("old_hashes")).toArray();
            if (oldHashes.isEmpty() || file.value(QStringLiteral("missing")).toInt() != 0) {
                continue;
            }
            ReplacedSong replaced;
            replaced.relpath = file.value(QStringLiteral("relpath")).toString();
            replaced.localPath = localPathInside(libraryRoot, replaced.relpath);
            const QString newHash = file.value(QStringLiteral("audio_hash")).toString();
            if (replaced.localPath.isEmpty() || newHash.size() != 64 ||
                    declined.value(replaced.relpath) == newHash ||
                    !QFileInfo::exists(replaced.localPath)) {
                continue;
            }
            replaced.newHash = newHash.toLatin1();
            for (const auto& hash : oldHashes) {
                replaced.oldHashes.append(hash.toString().toLatin1());
            }
            replaced.fileId = file.value(QStringLiteral("id")).toInt();
            replaced.size = file.value(QStringLiteral("size")).toInteger();
            replaced.songRev = song.value(QStringLiteral("rev")).toInteger();
            replaced.boxSeconds = file.value(QStringLiteral("seconds")).toDouble();
            replaced.boxSampleRate = file.value(QStringLiteral("samplerate")).toInt();
            if (title.isEmpty()) {
                replaced.name = QFileInfo(replaced.localPath).fileName();
            } else {
                replaced.name = artist.isEmpty() ? title : artist + QStringLiteral(" - ") + title;
            }
            out.append(replaced);
        }
    }
    return out;
}

QList<ReplacedSong> olderVersionsHere(const QList<ReplacedSong>& candidates) {
    QList<ReplacedSong> out;
    for (const ReplacedSong& candidate : candidates) {
        ReplacedSong song = candidate;
        const QByteArray here = audioHash(song.localPath);
        if (here.isEmpty() || here == song.newHash || !song.oldHashes.contains(here)) {
            if (here != song.newHash) {
                kLogger.info() << "replaced on the box, but the file here is none of its earlier "
                                  "versions, left alone:"
                               << song.localPath;
            }
            continue;
        }
        mixxx::TrackMetadata metadata;
        if (readFile(song.localPath, &metadata)) {
            const auto streamInfo = metadata.getStreamInfo();
            const double seconds = streamInfo.getDuration().toDoubleSeconds();
            if (seconds > 0 && song.boxSeconds > 0) {
                song.secondsLonger = song.boxSeconds - seconds;
                song.otherLength = std::abs(song.secondsLonger) > kSameLengthSeconds;
            }
            const auto sampleRate = streamInfo.getSignalInfo().getSampleRate();
            song.otherSampleRate = song.boxSampleRate > 0 && sampleRate.isValid() &&
                    static_cast<int>(sampleRate.value()) != song.boxSampleRate;
        }
        out.append(song);
    }
    return out;
}

bool swapAudioFile(const QString& part,
        const QString& target,
        const QByteArray& expectedHash,
        QString* pProblem) {
    if (expectedHash.isEmpty() ||
            audioHash(part, QFileInfo(target).suffix()) != expectedHash) {
        *pProblem = QObject::tr("the download is not complete");
        return false;
    }
    const QString old = target + kOldSuffix;
    if (QFile::exists(old) && !QFile::remove(old)) {
        *pProblem = QObject::tr("a leftover file can't be removed: %1").arg(old);
        return false;
    }
    if (!QFile::rename(target, old)) {
        *pProblem = QObject::tr("the file is in use");
        return false;
    }
    if (!QFile::rename(part, target)) {
        *pProblem = QObject::tr("the new file can't be put in place");
        if (!QFile::rename(old, target)) {
            kLogger.warning() << "the old file is still at" << old;
        }
        return false;
    }
    if (!QFile::remove(old)) {
        kLogger.warning() << "could not delete the replaced file" << old;
    }
    return true;
}

void recoverOldFile(const QString& target) {
    const QString old = target + kOldSuffix;
    if (!QFile::exists(target) && QFile::exists(old)) {
        kLogger.info() << "unfinished swap, the old file goes back:" << target
                       << QFile::rename(old, target);
    }
}

void renewAfterSwap(const TrackPointer& pTrack, AnalysisDao& analysisDao, const QSqlDatabase& db) {
    if (!pTrack) {
        return;
    }
    analysisDao.deleteAnalysesForTrack(pTrack->getId());
    pTrack->setWaveform(WaveformPointer());
    pTrack->setWaveformSummary(WaveformPointer());
    mixxx::stempair::forgetOffset(db, pTrack->getId());
    mixxx::TrackMetadata metadata;
    if (!readFile(pTrack->getLocation(), &metadata)) {
        pTrack->setReplayGain(mixxx::ReplayGain()); // measured at the next load
        return;
    }
    // Without a gain in the file this is "none", so it is measured at the next load too.
    pTrack->setReplayGain(metadata.getTrackInfo().getReplayGain());
    if (!pTrack->hasStreamInfoFromSource() && metadata.getStreamInfo().isValid()) {
        pTrack->setAudioProperties(metadata.getStreamInfo()); // else: at the next load
    }
}

bool forgetLaptopFile(const QString& settingsPath, const QString& relpath) {
    LaptopFileMap files;
    if (!readLaptopFiles(settingsPath, &files) || files.remove(relpath) == 0) {
        return true; // not known: nothing to forget
    }
    return writeLaptopFiles(settingsPath, files);
}

} // namespace boxsync
