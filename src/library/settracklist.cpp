#include "library/settracklist.h"

#include <fileref.h>
#include <id3v2header.h>
#include <id3v2tag.h>
#include <mpegfile.h>
#include <tpropertymap.h>

#include <algorithm>

#include <QFile>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QSqlQuery>

#include "library/relatedtracks.h"
#include "library/trackcollection.h"
#include "library/trackcollectionmanager.h"
#include "track/taglib/trackmetadata_file.h"
#include "track/track.h"
#include "util/assert.h"
#include "util/logger.h"

namespace mixxx {
namespace settracklist {

namespace {

const Logger kLogger("SetTracklist");

constexpr int kFormatVersion = 1;
const QString kFormatKey = QStringLiteral("andySetTracklist");

TagLib::String toTagLibString(const QString& str) {
    const QByteArray utf8 = str.toUtf8();
    return TagLib::String(utf8.constData(), TagLib::String::UTF8);
}

QString toQString(const TagLib::String& str) {
    return QString::fromStdString(str.to8Bit(true));
}

enum class TagRoom {
    Rejected,     // this tag type can't hold the key (e.g. WAV RIFF INFO)
    FitsInPlace,  // MP3 whose ID3v2 tag has room: only the tag bytes change
    NeedsRewrite, // saving would move the audio (bigger tag, FLAC, Ogg, ...)
};

// Audit F4: find out what saving the tag would do, without saving.
TagRoom tagRoom(const QString& audioLocation, const TagLib::String& value) {
    TagLib::FileRef file(TAGLIB_FILENAME_FROM_QSTRING(audioLocation), false);
    if (file.isNull()) {
        return TagRoom::Rejected;
    }
    auto* pMpeg = dynamic_cast<TagLib::MPEG::File*>(file.file());
    // Size of the existing ID3v2 tag incl. padding, read before render()
    // (which updates the header).
    const unsigned int oldTagSize = pMpeg && pMpeg->hasID3v2Tag()
            ? pMpeg->ID3v2Tag(false)->header()->completeTagSize()
            : 0;
    TagLib::PropertyMap properties = file.file()->properties();
    properties.replace(kTagKey, TagLib::StringList(value));
    const TagLib::PropertyMap rejected = file.file()->setProperties(properties);
    if (rejected.contains(kTagKey)) {
        return TagRoom::Rejected;
    }
    // FileRef::save() writes ID3v2.4, the same as render(). An equal size
    // means TagLib overwrites the old tag in place, the audio stays put.
    if (oldTagSize > 0 && pMpeg->ID3v2Tag(false) &&
            pMpeg->ID3v2Tag(false)->render().size() == oldTagSize) {
        return TagRoom::FitsInPlace;
    }
    return TagRoom::NeedsRewrite;
}

bool saveTag(const QString& audioLocation, const TagLib::String& value) {
    {
        TagLib::FileRef file(TAGLIB_FILENAME_FROM_QSTRING(audioLocation));
        if (file.isNull()) {
            return false;
        }
        TagLib::PropertyMap properties = file.file()->properties();
        properties.replace(kTagKey, TagLib::StringList(value));
        const TagLib::PropertyMap rejected = file.file()->setProperties(properties);
        if (rejected.contains(kTagKey)) {
            return false;
        }
        if (!file.save()) {
            return false;
        }
        // Closed here: TagLib 1.x on Windows opens files sharing READ only,
        // so a second open while this writer is still open fails.
    }
    // Some tag types take any key on set but drop it on save; trust only
    // what reads back.
    TagLib::FileRef check(TAGLIB_FILENAME_FROM_QSTRING(audioLocation));
    return !check.isNull() && check.file()->properties().contains(kTagKey);
}

// Same audio stream before and after a tag change (length and format).
bool sameAudio(const QString& location1, const QString& location2) {
    TagLib::FileRef file1(TAGLIB_FILENAME_FROM_QSTRING(location1));
    TagLib::FileRef file2(TAGLIB_FILENAME_FROM_QSTRING(location2));
    if (file1.isNull() || file2.isNull() || !file1.audioProperties() ||
            !file2.audioProperties()) {
        return false;
    }
    const auto* p1 = file1.audioProperties();
    const auto* p2 = file2.audioProperties();
    return p1->lengthInMilliseconds() == p2->lengthInMilliseconds() &&
            p1->sampleRate() == p2->sampleRate() &&
            p1->channels() == p2->channels() && p1->bitrate() == p2->bitrate();
}

// Audit F4: a tag that doesn't fit makes TagLib rewrite the whole file; a
// crash or power cut in the middle would damage the recording. So the
// rewrite happens on a copy next to it, is checked, and only then swapped
// in. The original is kept until the copy has its name (Windows can't
// rename over an existing file); after a crash both are still there.
bool saveTagViaCopy(const QString& audioLocation, const TagLib::String& value) {
    const QFileInfo info(audioLocation);
    const QString tmp = info.dir().filePath(
            info.completeBaseName() + QStringLiteral(".tracklist-new.") + info.suffix());
    const QString old = info.dir().filePath(
            info.completeBaseName() + QStringLiteral(".tracklist-old.") + info.suffix());
    QFile::remove(tmp);
    if (!QFile::copy(audioLocation, tmp)) {
        kLogger.warning() << "Could not copy" << audioLocation << "to add the tracklist";
        QFile::remove(tmp);
        return false;
    }
    if (!saveTag(tmp, value) || !sameAudio(audioLocation, tmp)) {
        kLogger.warning() << "Tracklist copy failed the check, original untouched:"
                          << audioLocation;
        QFile::remove(tmp);
        return false;
    }
    QFile::remove(old);
    if (!QFile::rename(audioLocation, old)) {
        // locked (open in another program): keep the original as it is
        QFile::remove(tmp);
        return false;
    }
    if (!QFile::rename(tmp, audioLocation)) {
        QFile::rename(old, audioLocation);
        QFile::remove(tmp);
        return false;
    }
    QFile::remove(old);
    return true;
}

bool writeTag(const QString& audioLocation, const QByteArray& json) {
    const TagLib::String value = toTagLibString(QString::fromUtf8(json));
    switch (tagRoom(audioLocation, value)) {
    case TagRoom::Rejected:
        // e.g. a WAV file's RIFF INFO tag: only the sidecar holds the list.
        return false;
    case TagRoom::FitsInPlace:
        return saveTag(audioLocation, value);
    case TagRoom::NeedsRewrite:
        return saveTagViaCopy(audioLocation, value);
    }
    return false;
}

QByteArray readTag(const QString& audioLocation) {
    TagLib::FileRef file(TAGLIB_FILENAME_FROM_QSTRING(audioLocation), false);
    if (file.isNull()) {
        return {};
    }
    const TagLib::PropertyMap properties = file.file()->properties();
    const auto it = properties.find(kTagKey);
    if (it == properties.end() || it->second.isEmpty()) {
        return {};
    }
    return toQString(it->second.front()).toUtf8();
}

TrackPointer findTrack(TrackCollectionManager* pTrackCollectionManager, const Entry& entry) {
    if (!entry.location.isEmpty()) {
        const TrackPointer pTrack = pTrackCollectionManager->getTrackByRef(
                TrackRef::fromFilePath(entry.location));
        if (pTrack) {
            return pTrack;
        }
    }
    // Moved or re-imported since the recording: same artist + title.
    if (entry.title.isEmpty()) {
        return {};
    }
    QSqlQuery query(pTrackCollectionManager->internalCollection()->database());
    query.prepare(QStringLiteral(
            "SELECT id FROM library WHERE mixxx_deleted=0 "
            "AND title=:title COLLATE NOCASE AND artist=:artist COLLATE NOCASE "
            "LIMIT 1"));
    query.bindValue(QStringLiteral(":title"), entry.title);
    query.bindValue(QStringLiteral(":artist"), entry.artist);
    if (!query.exec() || !query.next()) {
        return {};
    }
    return pTrackCollectionManager->getTrackById(TrackId(query.value(0)));
}

} // namespace

QByteArray toJson(const QList<Entry>& entries, bool withLocations) {
    QJsonArray tracks;
    for (const Entry& entry : entries) {
        QJsonObject track{
                {QStringLiteral("artist"), entry.artist},
                {QStringLiteral("title"), entry.title},
                {QStringLiteral("startMs"), entry.startMillis},
                {QStringLiteral("playedMs"), entry.playedMillis},
        };
        if (entry.mainMillis >= 0) {
            track.insert(QStringLiteral("mainMs"), entry.mainMillis);
        }
        if (withLocations) {
            track.insert(QStringLiteral("location"), entry.location);
        }
        tracks.append(track);
    }
    const QJsonObject root{
            {kFormatKey, kFormatVersion},
            {QStringLiteral("tracks"), tracks},
    };
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

QList<Entry> fromJson(const QByteArray& json) {
    const QJsonDocument doc = QJsonDocument::fromJson(json);
    if (!doc.isObject() || !doc.object().contains(kFormatKey)) {
        return {};
    }
    QList<Entry> entries;
    const QJsonArray tracks = doc.object().value(QStringLiteral("tracks")).toArray();
    for (const QJsonValue& value : tracks) {
        const QJsonObject obj = value.toObject();
        Entry entry;
        entry.location = obj.value(QStringLiteral("location")).toString();
        entry.artist = obj.value(QStringLiteral("artist")).toString();
        entry.title = obj.value(QStringLiteral("title")).toString();
        entry.startMillis = obj.value(QStringLiteral("startMs")).toInteger();
        entry.playedMillis = obj.value(QStringLiteral("playedMs")).toInteger();
        entry.mainMillis = obj.value(QStringLiteral("mainMs")).toInteger(-1);
        if (!entry.location.isEmpty() || !entry.title.isEmpty()) {
            entries.append(entry);
        }
    }
    return entries;
}

QString sidecarPath(const QString& audioLocation) {
    const QFileInfo info(audioLocation);
    return info.dir().filePath(info.completeBaseName() + QString::fromLatin1(kSidecarSuffix));
}

bool writeSidecar(const QString& audioLocation, const QList<Entry>& entries) {
    if (entries.isEmpty()) {
        return false;
    }
    QSaveFile sidecar(sidecarPath(audioLocation));
    bool written = false;
    if (sidecar.open(QIODevice::WriteOnly)) {
        sidecar.write(QJsonDocument::fromJson(toJson(entries)).toJson(QJsonDocument::Indented));
        written = sidecar.commit();
    }
    if (!written) {
        kLogger.warning() << "Could not write" << sidecarPath(audioLocation);
    }
    return written;
}

bool write(const QString& audioLocation, const QList<Entry>& entries) {
    if (entries.isEmpty()) {
        return false;
    }
    // F3: no local paths inside the recording itself, only in the sidecar.
    const bool tagWritten = writeTag(audioLocation, toJson(entries, false));
    if (!tagWritten) {
        kLogger.info() << "Tracklist not stored in the tags of" << audioLocation;
    }
    const bool sidecarWritten = writeSidecar(audioLocation, entries);
    return tagWritten || sidecarWritten;
}

QList<Entry> read(const QString& audioLocation) {
    QFile sidecar(sidecarPath(audioLocation));
    if (sidecar.open(QIODevice::ReadOnly)) {
        const QList<Entry> entries = fromJson(sidecar.readAll());
        if (!entries.isEmpty()) {
            return entries;
        }
    }
    return fromJson(readTag(audioLocation));
}

qint64 reachedAtMillis(const Entry& entry) {
    return entry.startMillis + std::min(kReachedMillis, entry.playedMillis);
}

int markEntries(TrackCollectionManager* pTrackCollectionManager,
        const UserSettingsPointer& pConfig,
        const QList<Entry>& entries,
        bool played) {
    VERIFY_OR_DEBUG_ASSERT(pTrackCollectionManager) {
        return 0;
    }
    QList<TrackPointer> marked;
    for (const Entry& entry : entries) {
        const TrackPointer pTrack = findTrack(pTrackCollectionManager, entry);
        if (!pTrack) {
            kLogger.info() << "Set song not in the library:" << entry.artist
                           << "-" << entry.title << entry.location;
            continue;
        }
        pTrack->updatePlayedStatusKeepPlayCount(played);
        marked.append(pTrack);
    }
    relatedtracks::propagatePlayedStateForTracks(pTrackCollectionManager,
            pConfig,
            marked,
            played,
            relatedtracks::PlayCountMode::FlagOnly);
    return static_cast<int>(marked.size());
}

int markSetsOf(TrackCollectionManager* pTrackCollectionManager,
        const UserSettingsPointer& pConfig,
        const QList<TrackPointer>& tracks,
        bool played) {
    int count = 0;
    for (const TrackPointer& pTrack : tracks) {
        if (!pTrack) {
            continue;
        }
        const QList<Entry> entries = read(pTrack->getLocation());
        if (!entries.isEmpty()) {
            count += markEntries(pTrackCollectionManager, pConfig, entries, played);
        }
    }
    return count;
}

} // namespace settracklist
} // namespace mixxx
