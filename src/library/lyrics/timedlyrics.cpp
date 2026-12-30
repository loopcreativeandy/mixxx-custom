#include "library/lyrics/timedlyrics.h"

#include <QFileInfo>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QUuid>
#include <algorithm>

#include "library/lyrics/lyricsindex.h"
#include "library/lyrics/lyricwordsloader.h"
#include "library/stemoriginal.h"
#include "library/trackcollection.h"
#include "library/trackcollectionmanager.h"
#include "moc_timedlyrics.cpp"

namespace {

TimedLyrics* s_pInstance = nullptr;

/// As in the lyrics search: typing in the search bar doesn't read the library every time.
constexpr qint64 kMappingMaxAgeMs = 1000;

} // anonymous namespace

// static
bool TimedLyrics::parseRule(const QString& argument, Rule* pRule) {
    const QString arg = argument.trimmed().toLower();
    if (arg == QLatin1String("timed")) {
        *pRule = Rule::Timed;
    } else if (arg == QLatin1String("written")) {
        *pRule = Rule::Written;
    } else {
        return false;
    }
    return true;
}

TimedLyrics::TimedLyrics(UserSettingsPointer pConfig,
        TrackCollectionManager* pTrackCollectionManager,
        QObject* pParent)
        : QObject(pParent),
          m_pConfig(std::move(pConfig)),
          m_pTrackCollectionManager(pTrackCollectionManager) {
    s_pInstance = this;
}

TimedLyrics::~TimedLyrics() {
    if (s_pInstance == this) {
        s_pInstance = nullptr;
    }
}

// static
TimedLyrics* TimedLyrics::instance() {
    return s_pInstance;
}

QList<TrackId> TimedLyrics::tracksMatching(Rule rule) {
    refresh();
    QList<TrackId> ids;
    for (auto it = m_heardByTrack.constBegin(); it != m_heardByTrack.constEnd(); ++it) {
        if (rule == Rule::Timed || !it.value()) {
            ids.append(it.key());
        }
    }
    std::sort(ids.begin(), ids.end());
    return ids;
}

bool TimedLyrics::matches(Rule rule, TrackId trackId) {
    if (!m_mappingAge.isValid()) {
        refresh();
    }
    const auto it = m_heardByTrack.constFind(trackId);
    return it != m_heardByTrack.constEnd() && (rule == Rule::Timed || !it.value());
}

void TimedLyrics::refresh() {
    const QString filePath = LyricsIndex::findFile(m_pConfig, m_pTrackCollectionManager);
    const QFileInfo info(filePath);
    const bool exists = !filePath.isEmpty() && info.exists();
    const QDateTime modified = exists ? info.lastModified() : QDateTime();
    const qint64 size = exists ? info.size() : -1;
    // The box sync may have swapped in a newer file since.
    if (filePath != m_filePath || modified != m_fileModified || size != m_fileSize) {
        m_filePath = filePath;
        m_fileModified = modified;
        m_fileSize = size;
        m_mappingAge.invalidate();
        m_paths.clear();
        m_entries.clear();
        if (exists) {
            readFile(filePath);
        }
    }
    if (!m_mappingAge.isValid() || m_mappingAge.hasExpired(kMappingMaxAgeMs)) {
        mapLibrary();
        m_mappingAge.start();
    }
}

void TimedLyrics::readFile(const QString& filePath) {
    const QString connectionName =
            QStringLiteral("timedlyrics-") + QUuid::createUuid().toString();
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connectionName);
        db.setDatabaseName(filePath);
        db.setConnectOptions(QStringLiteral("QSQLITE_OPEN_READONLY"));
        if (db.open()) {
            QSqlQuery query(db);
            query.setForwardOnly(true);
            // A file from before there were word times has no such table: no songs.
            if (query.exec(QStringLiteral(
                        "SELECT rel_path, heard, length(words) > 2 FROM word_times"))) {
                while (query.next()) {
                    m_paths.addEntry(query.value(0).toString());
                    m_entries.push_back({query.value(2).toBool(), query.value(1).toInt() != 0});
                }
            }
        }
    }
    QSqlDatabase::removeDatabase(connectionName);
}

void TimedLyrics::mapLibrary() {
    m_heardByTrack.clear();
    if (m_entries.empty()) {
        return;
    }
    const auto tracks = SidecarPathMatcher::readLibraryTracks(m_pTrackCollectionManager);
    for (const auto& track : tracks) {
        if (mixxx::stemoriginal::isStemFileLocation(track.location)) {
            continue; // has no entry of its own
        }
        const int row = LyricWordsLoader::rowFor(m_paths, track.location);
        if (row >= 0 && m_entries[static_cast<size_t>(row)].hasWords) {
            m_heardByTrack.insert(track.trackId, m_entries[static_cast<size_t>(row)].heard);
        }
    }
    const auto originalByStem = mixxx::stemoriginal::findOriginalsOfAllStems(
            m_pTrackCollectionManager->internalCollection()->database());
    for (auto it = originalByStem.constBegin(); it != originalByStem.constEnd(); ++it) {
        const auto original = m_heardByTrack.constFind(it.value());
        if (original != m_heardByTrack.constEnd()) {
            const bool heard = original.value(); // insert() may move what it points to
            m_heardByTrack.insert(it.key(), heard);
        }
    }
}
