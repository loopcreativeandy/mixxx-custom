#include "library/bargrid/bargridstore.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QSqlError>
#include <QSqlQuery>
#include <functional>
#include <optional>

#include "moc_bargridstore.cpp"
#include "track/track.h"
#include "util/logger.h"

namespace mixxx::bargrid {

namespace {

const mixxx::Logger kLogger("BarGrid");

Store* s_pInstance = nullptr;

size_t cueKeyOf(const QList<CuePointer>& cues) {
    size_t key = qHash(cues.size());
    for (const CuePointer& pCue : cues) {
        if (!pCue) {
            continue;
        }
        const audio::FramePos position = pCue->getPosition();
        key = qHashMulti(key,
                pCue->getHotCue(),
                position.isValid() ? position.value() : -1.0,
                pCue->getLabel());
    }
    return key;
}

} // namespace

bool ensureTable(const QSqlDatabase& db) {
    QSqlQuery query(db);
    if (!query.exec(QStringLiteral(
                "CREATE TABLE IF NOT EXISTS andy_bar_grid ("
                "track_id INTEGER PRIMARY KEY, "
                "mode INTEGER NOT NULL DEFAULT 0, "
                "ones TEXT NOT NULL DEFAULT '[]', "
                "ones_soft INTEGER NOT NULL DEFAULT 0, "
                "approved INTEGER NOT NULL DEFAULT 0, "
                "grid_sig TEXT, "
                "changed_at TEXT NOT NULL)"))) {
        kLogger.warning() << "could not create andy_bar_grid:" << query.lastError().text();
        return false;
    }
    return true;
}

int removeOrphans(const QSqlDatabase& db) {
    QSqlQuery query(db);
    if (!query.exec(QStringLiteral(
                "DELETE FROM andy_bar_grid "
                "WHERE track_id NOT IN (SELECT id FROM library)"))) {
        kLogger.warning() << "orphan cleanup failed:" << query.lastError().text();
        return -1;
    }
    return query.numRowsAffected();
}

QString onesToJson(const QList<double>& ones) {
    QJsonArray array;
    for (double one : ones) {
        array.append(one);
    }
    return QString::fromUtf8(QJsonDocument(array).toJson(QJsonDocument::Compact));
}

QList<double> onesFromJson(const QString& json) {
    QList<double> ones;
    const QJsonDocument doc = QJsonDocument::fromJson(json.toUtf8());
    if (!doc.isArray()) {
        return ones;
    }
    const QJsonArray array = doc.array();
    for (const QJsonValue& value : array) {
        if (value.isDouble()) {
            ones.append(value.toDouble());
        }
    }
    return ones;
}

RowMap loadAll(const QSqlDatabase& db) {
    RowMap map;
    QSqlQuery query(db);
    if (!query.exec(QStringLiteral(
                "SELECT track_id, mode, ones, ones_soft, approved, grid_sig "
                "FROM andy_bar_grid"))) {
        kLogger.warning() << "could not read andy_bar_grid:" << query.lastError().text();
        return map;
    }
    while (query.next()) {
        Row row;
        row.mode = query.value(1).toInt() == static_cast<int>(Mode::NoOnes)
                ? Mode::NoOnes
                : Mode::Bars;
        row.ones = onesFromJson(query.value(2).toString());
        row.onesSoft = query.value(3).toInt() != 0;
        row.approved = query.value(4).toInt() != 0;
        row.gridSig = query.value(5).toString();
        map.insert(TrackId(query.value(0)), row);
    }
    return map;
}

bool storeRow(const QSqlDatabase& db, TrackId id, const Row& row, const QDateTime& time) {
    QSqlQuery query(db);
    query.prepare(QStringLiteral(
            "INSERT OR REPLACE INTO andy_bar_grid "
            "(track_id, mode, ones, ones_soft, approved, grid_sig, changed_at) "
            "VALUES (:id, :mode, :ones, :soft, :approved, :sig, :at)"));
    query.bindValue(QStringLiteral(":id"), id.toVariant());
    query.bindValue(QStringLiteral(":mode"), static_cast<int>(row.mode));
    query.bindValue(QStringLiteral(":ones"), onesToJson(row.ones));
    query.bindValue(QStringLiteral(":soft"), row.onesSoft ? 1 : 0);
    query.bindValue(QStringLiteral(":approved"), row.approved ? 1 : 0);
    query.bindValue(QStringLiteral(":sig"),
            row.gridSig.isEmpty() ? QVariant() : QVariant(row.gridSig));
    query.bindValue(QStringLiteral(":at"), time.toString(Qt::ISODate));
    if (!query.exec()) {
        kLogger.warning() << "could not store a bar grid row:" << query.lastError().text();
        return false;
    }
    return true;
}

bool deleteRow(const QSqlDatabase& db, TrackId id) {
    QSqlQuery query(db);
    query.prepare(QStringLiteral("DELETE FROM andy_bar_grid WHERE track_id = :id"));
    query.bindValue(QStringLiteral(":id"), id.toVariant());
    if (!query.exec()) {
        kLogger.warning() << "could not delete a bar grid row:" << query.lastError().text();
        return false;
    }
    return true;
}

Store::Store(const QSqlDatabase& db, QObject* pParent)
        : QObject(pParent),
          m_db(db) {
    if (ensureTable(m_db)) {
        const int removed = removeOrphans(m_db);
        if (removed > 0) {
            kLogger.info() << "removed" << removed << "bar grid row(s) of deleted tracks";
        }
        m_rows = loadAll(m_db);
    }
    kLogger.info() << m_rows.size() << "bar grid row(s)";
    s_pInstance = this;
}

Store::~Store() {
    if (s_pInstance == this) {
        s_pInstance = nullptr;
    }
}

Store* Store::instance() {
    return s_pInstance;
}

const Row* Store::row(TrackId id) const {
    const auto it = m_rows.constFind(id);
    return it == m_rows.constEnd() ? nullptr : &it.value();
}

bool Store::setRow(TrackId id, const Row& row) {
    if (!id.isValid()) {
        return false;
    }
    if (!storeRow(m_db, id, row, QDateTime::currentDateTime())) {
        return false;
    }
    m_rows.insert(id, row);
    ++m_generation;
    emit changed(id);
    return true;
}

bool Store::removeRow(TrackId id) {
    if (!m_rows.contains(id)) {
        return true;
    }
    if (!deleteRow(m_db, id)) {
        return false;
    }
    m_rows.remove(id);
    ++m_generation;
    emit changed(id);
    return true;
}

TrackBars computeBars(const Row* pRow,
        const QList<CuePointer>& cues,
        const QString& comment,
        const BeatsPointer& pBeats) {
    TrackBars bars;
    bars.resolved = resolve(pRow, cues, comment, pBeats);
    if (!pBeats) {
        return bars;
    }
    bars.counter = BarCounter::fromResolved(*pBeats, bars.resolved);
    bars.irregular = bars.counter.isIrregular();
    bars.sig = fingerprint(*pBeats, bars.resolved, bars.counter);
    bars.approved = pRow && pRow->approved && pRow->gridSig == bars.sig;
    return bars;
}

TrackBars barsForTrack(const Track& track) {
    const Store* pStore = Store::instance();
    const Row* pRow = pStore ? pStore->row(track.getId()) : nullptr;
    return computeBars(pRow, track.getCuePoints(), track.getComment(), track.getBeats());
}

namespace {

using RowEdit = std::function<std::optional<Row>(const Row* pRow, const TrackBars& bars)>;

/// Store thread only.
bool applyEdit(const TrackPointer& pTrack, const RowEdit& edit) {
    Store* pStore = Store::instance();
    if (!pStore || !pTrack || !pTrack->getId().isValid()) {
        return false;
    }
    const Row* pRow = pStore->row(pTrack->getId());
    const TrackBars bars = computeBars(
            pRow, pTrack->getCuePoints(), pTrack->getComment(), pTrack->getBeats());
    const std::optional<Row> row = edit(pRow, bars);
    if (!row) {
        return false;
    }
    return pStore->setRow(pTrack->getId(), *row);
}

void postEdit(const TrackPointer& pTrack, RowEdit edit, const char* what) {
    Store* pStore = Store::instance();
    if (!pStore || !pTrack) {
        return;
    }
    // Always queued: callers hold engine/cue mutexes.
    QMetaObject::invokeMethod(
            pStore,
            [pTrack, edit = std::move(edit), what]() {
                if (applyEdit(pTrack, edit)) {
                    kLogger.info() << what << pTrack->getId();
                }
            },
            Qt::QueuedConnection);
}

} // namespace

void noteCueSet(const TrackPointer& pTrack, audio::FramePos position) {
    postEdit(
            pTrack,
            [position](const Row* pRow, const TrackBars& bars) {
                return rowAfterCueSet(pRow, bars.resolved, position);
            },
            "soft ONE from the first cue, track");
}

void noteGridAligned(const TrackPointer& pTrack, audio::FramePos position) {
    postEdit(
            pTrack,
            [position](const Row* pRow, const TrackBars& bars) {
                return rowAfterGridAligned(pRow, bars.resolved, position);
            },
            "ONE from align beat grid here, track");
}

bool setOneAt(const TrackPointer& pTrack, audio::FramePos position) {
    if (!pTrack) {
        return false;
    }
    const BeatsPointer pBeats = pTrack->getBeats();
    if (!pBeats || !position.isValid()) {
        return false;
    }
    return applyEdit(pTrack, [&](const Row* pRow, const TrackBars& bars) -> std::optional<Row> {
        return rowWithOneSet(pRow, bars.resolved, *pBeats, position);
    });
}

bool removeOneAt(const TrackPointer& pTrack, audio::FramePos position) {
    if (!pTrack) {
        return false;
    }
    const BeatsPointer pBeats = pTrack->getBeats();
    if (!pBeats || !position.isValid()) {
        return false;
    }
    return applyEdit(pTrack, [&](const Row* pRow, const TrackBars&) {
        return rowWithOneRemoved(pRow, *pBeats, position);
    });
}

bool setNoOnes(const TrackPointer& pTrack, bool noOnes) {
    return applyEdit(pTrack, [noOnes](const Row* pRow, const TrackBars&) -> std::optional<Row> {
        return rowWithMode(pRow, noOnes ? Mode::NoOnes : Mode::Bars);
    });
}

bool setGridApproved(const TrackPointer& pTrack, bool approve) {
    return applyEdit(pTrack, [approve](const Row* pRow, const TrackBars& bars) {
        return approve ? rowApproved(pRow, bars.resolved, bars.sig)
                       : rowApprovalRemoved(pRow);
    });
}

const TrackBars& BarsCache::get(const TrackPointer& pTrack) {
    if (!pTrack) {
        m_pTrack = nullptr;
        m_pBeats.reset();
        m_bars = TrackBars();
        m_valid = false;
        return m_bars;
    }
    const BeatsPointer pBeats = pTrack->getBeats();
    const QList<CuePointer> cues = pTrack->getCuePoints();
    const size_t cueKey = cueKeyOf(cues);
    const QString comment = pTrack->getComment();
    const Store* pStore = Store::instance();
    const quint64 generation = pStore ? pStore->generation() : 0;
    if (m_valid && m_pTrack == pTrack.get() && m_pBeats == pBeats &&
            m_generation == generation && m_cueKey == cueKey && m_comment == comment) {
        return m_bars;
    }
    m_pTrack = pTrack.get();
    m_pBeats = pBeats;
    m_generation = generation;
    m_cueKey = cueKey;
    m_comment = comment;
    m_bars = computeBars(pStore ? pStore->row(pTrack->getId()) : nullptr, cues, comment, pBeats);
    m_valid = true;
    return m_bars;
}

} // namespace mixxx::bargrid
