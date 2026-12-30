#include "library/lyrics/lyricwordsloader.h"

#include <QFileInfo>
#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QUuid>
#include <QtConcurrentRun>
#include <algorithm>

#include "library/dao/trackdao.h"
#include "library/lyrics/lyricsindex.h"
#include "library/sidecar/sidecarpathmatcher.h"
#include "library/stemoriginal.h"
#include "library/stempairfollower.h"
#include "library/trackcollection.h"
#include "library/trackcollectionmanager.h"
#include "mixer/playermanager.h"
#include "moc_lyricwordsloader.cpp"
#include "track/track.h"

LyricWordsLoader::LyricWordsLoader(UserSettingsPointer pConfig,
        TrackCollectionManager* pTrackCollectionManager,
        QObject* pParent)
        : QObject(pParent),
          m_pConfig(std::move(pConfig)),
          m_pTrackCollectionManager(pTrackCollectionManager) {
}

LyricWordsLoader::Source LyricWordsLoader::sourceFor(const Track& track) const {
    const QString location = track.getLocation();
    if (!mixxx::stemoriginal::isStemFileLocation(location)) {
        return {location, {}};
    }
    const QSqlDatabase db = m_pTrackCollectionManager->internalCollection()->database();
    const TrackId originalId = mixxx::stemoriginal::findOriginalTrackId(db, track);
    if (!originalId.isValid()) {
        return {};
    }
    Source source;
    source.location = m_pTrackCollectionManager->internalCollection()
                              ->getTrackDAO()
                              .getTrackLocation(originalId);
    const auto measured = mixxx::stempair::cachedOffset(db, track.getId(), originalId);
    source.shift.useStemDelta = !measured.has_value();
    source.shift.stemSeconds = measured.value_or(0.0);
    return source;
}

void LyricWordsLoader::slotTrackChanged(
        const QString& group, TrackPointer pNewTrack, TrackPointer pOldTrack) {
    Q_UNUSED(pOldTrack);
    if (pNewTrack && PlayerManager::isDeckGroup(group)) {
        load(pNewTrack);
    }
}

void LyricWordsLoader::load(const TrackPointer& pTrack) {
    const Source source = sourceFor(*pTrack);
    const QString filePath = source.location.isEmpty()
            ? QString()
            : LyricsIndex::findFile(m_pConfig, m_pTrackCollectionManager);
    if (filePath.isEmpty()) {
        pTrack->setLyricWords(nullptr);
        return;
    }
    auto* pWatcher = new QFutureWatcher<LyricWordsPointer>(this);
    connect(pWatcher,
            &QFutureWatcher<LyricWordsPointer>::finished,
            this,
            [pWatcher, pTrack]() {
                pTrack->setLyricWords(pWatcher->result());
                pWatcher->deleteLater();
            });
    pWatcher->setFuture(QtConcurrent::run([filePath, source]() {
        return read(filePath, source);
    }));
}

// static
int LyricWordsLoader::rowFor(const SidecarPathMatcher& paths, const QString& location) {
    const int row = paths.rowForLocation(location);
    return row >= 0 ? row : paths.rowForBasename(location, 0.0);
}

// static
LyricWordsPointer LyricWordsLoader::read(const QString& filePath, const Source& source) {
    if (!QFileInfo::exists(filePath)) {
        return nullptr;
    }
    LyricWordsPointer pWords;
    const QString connectionName =
            QStringLiteral("lyricwords-") + QUuid::createUuid().toString();
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connectionName);
        db.setDatabaseName(filePath);
        db.setConnectOptions(QStringLiteral("QSQLITE_OPEN_READONLY"));
        if (db.open()) {
            QSqlQuery query(db);
            query.setForwardOnly(true);
            // A file from before there were word times has no such table: no words.
            SidecarPathMatcher paths;
            QStringList relPaths;
            if (query.exec(QStringLiteral("SELECT rel_path FROM word_times"))) {
                while (query.next()) {
                    relPaths.append(query.value(0).toString());
                    paths.addEntry(relPaths.last());
                }
            }
            const int row = rowFor(paths, source.location);
            if (row >= 0) {
                query.prepare(QStringLiteral(
                        "SELECT heard, start_shift, stem_delta, words "
                        "FROM word_times WHERE rel_path = ?"));
                query.addBindValue(relPaths.at(row));
                if (query.exec() && query.next()) {
                    const double shift = source.shift.useStemDelta
                            ? query.value(2).toDouble()
                            : query.value(1).toDouble() + source.shift.stemSeconds;
                    pWords = parse(query.value(3).toByteArray(),
                            shift,
                            query.value(0).toInt() != 0);
                }
            }
        }
    }
    QSqlDatabase::removeDatabase(connectionName);
    return pWords;
}

// static
LyricWordsPointer LyricWordsLoader::parse(
        const QByteArray& json, double shiftSeconds, bool heard) {
    auto pWords = std::make_shared<LyricWords>();
    pWords->heard = heard;
    const QJsonArray rows = QJsonDocument::fromJson(json).array();
    pWords->words.reserve(static_cast<size_t>(rows.size()));
    for (const auto& value : rows) {
        const QJsonArray row = value.toArray();
        LyricWord word;
        word.startSeconds = row.at(0).toDouble(-1.0) + shiftSeconds;
        word.endSeconds = row.at(1).toDouble(-1.0) + shiftSeconds;
        word.phrase = row.at(2).toInt();
        word.text = row.at(3).toString();
        if (row.size() < 4 || word.text.isEmpty() || word.endSeconds < word.startSeconds) {
            continue;
        }
        pWords->words.push_back(std::move(word));
    }
    if (pWords->words.empty()) {
        return nullptr;
    }
    std::stable_sort(pWords->words.begin(),
            pWords->words.end(),
            [](const LyricWord& a, const LyricWord& b) {
                return a.startSeconds < b.startSeconds;
            });
    return pWords;
}
