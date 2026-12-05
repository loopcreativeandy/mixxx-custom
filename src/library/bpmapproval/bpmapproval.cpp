#include "library/bpmapproval/bpmapproval.h"

#include <QSqlError>
#include <QSqlQuery>
#include <cmath>

#include "moc_bpmapproval.cpp"
#include "util/logger.h"

namespace mixxx::bpmapproval {

namespace {

const mixxx::Logger kLogger("BpmApproval");

Store* s_pInstance = nullptr;

} // namespace

bool sameBpm(double a, double b) {
    return std::abs(a - b) <= kTolerance;
}

State stateOf(const Entry* pEntry, double bpm) {
    if (!(bpm > 0)) {
        return State::NoBpm;
    }
    if (!pEntry || !sameBpm(pEntry->bpm, bpm)) {
        return State::NotApproved;
    }
    return pEntry->approved ? State::Approved : State::Removed;
}

bool matchesBoxBpm(double mixxxBpm, double boxBpm) {
    if (!(mixxxBpm > 0) || !(boxBpm > 0)) {
        return false;
    }
    return sameBpm(std::round(mixxxBpm), boxBpm) || sameBpm(mixxxBpm, boxBpm);
}

bool ensureTable(const QSqlDatabase& db) {
    QSqlQuery query(db);
    if (!query.exec(QStringLiteral(
                "CREATE TABLE IF NOT EXISTS andy_bpm_approved ("
                "track_id INTEGER PRIMARY KEY, "
                "bpm REAL NOT NULL, "
                "approved_at TEXT NOT NULL, "
                "approved INTEGER NOT NULL DEFAULT 1)"))) {
        kLogger.warning() << "could not create andy_bpm_approved:" << query.lastError().text();
        return false;
    }
    return true;
}

int removeOrphans(const QSqlDatabase& db) {
    QSqlQuery query(db);
    if (!query.exec(QStringLiteral(
                "DELETE FROM andy_bpm_approved "
                "WHERE track_id NOT IN (SELECT id FROM library)"))) {
        kLogger.warning() << "orphan cleanup failed:" << query.lastError().text();
        return -1;
    }
    return query.numRowsAffected();
}

EntryMap loadAll(const QSqlDatabase& db) {
    EntryMap map;
    QSqlQuery query(db);
    if (!query.exec(QStringLiteral(
                "SELECT track_id, bpm, approved FROM andy_bpm_approved"))) {
        kLogger.warning() << "could not read andy_bpm_approved:" << query.lastError().text();
        return map;
    }
    while (query.next()) {
        map.insert(TrackId(query.value(0)),
                Entry{query.value(1).toDouble(), query.value(2).toInt() != 0});
    }
    return map;
}

bool storeRows(const QSqlDatabase& db,
        const QHash<TrackId, double>& bpms,
        bool approved,
        const QDateTime& time) {
    if (bpms.isEmpty()) {
        return true;
    }
    QSqlDatabase conn = db;
    const bool transaction = conn.transaction();
    QSqlQuery query(db);
    query.prepare(QStringLiteral(
            "INSERT OR REPLACE INTO andy_bpm_approved (track_id, bpm, approved_at, approved) "
            "VALUES (:id, :bpm, :at, :approved)"));
    const QString at = time.toString(Qt::ISODate);
    for (auto it = bpms.constBegin(); it != bpms.constEnd(); ++it) {
        query.bindValue(QStringLiteral(":id"), it.key().toVariant());
        query.bindValue(QStringLiteral(":bpm"), it.value());
        query.bindValue(QStringLiteral(":at"), at);
        query.bindValue(QStringLiteral(":approved"), approved ? 1 : 0);
        if (!query.exec()) {
            kLogger.warning() << "could not store a BPM approval:" << query.lastError().text();
            if (transaction) {
                conn.rollback();
            }
            return false;
        }
    }
    return !transaction || conn.commit();
}

AutoApproveResult autoApprove(const QList<TrackBpm>& tracks,
        const QHash<QString, double>& boxHighBpms,
        const EntryMap& current) {
    QHash<QString, double> box;
    box.reserve(boxHighBpms.size());
    for (auto it = boxHighBpms.constBegin(); it != boxHighBpms.constEnd(); ++it) {
        box.insert(it.key().toLower(), it.value());
    }
    AutoApproveResult result;
    for (const TrackBpm& track : tracks) {
        if (track.relpath.isEmpty() || !(track.bpm > 0) || !track.id.isValid()) {
            continue;
        }
        const auto found = box.constFind(track.relpath.toLower());
        if (found == box.constEnd() || !(found.value() > 0)) {
            continue;
        }
        const auto row = current.constFind(track.id);
        const State state = stateOf(row == current.constEnd() ? nullptr : &row.value(), track.bpm);
        if (state == State::Approved) {
            ++result.alreadyApproved;
            continue;
        }
        if (state == State::Removed) {
            ++result.keptRemoved;
            continue;
        }
        if (matchesBoxBpm(track.bpm, found.value())) {
            result.approve.insert(track.id, track.bpm);
        } else {
            result.mismatches.append(QStringLiteral("%1: Mixxx %2, box %3")
                            .arg(track.label,
                                    QString::number(track.bpm, 'f', 2),
                                    QString::number(found.value(), 'g', 6)));
        }
    }
    result.mismatches.sort(Qt::CaseInsensitive);
    return result;
}

Store::Store(const QSqlDatabase& db, QObject* pParent)
        : QObject(pParent),
          m_db(db) {
    if (ensureTable(m_db)) {
        const int removed = removeOrphans(m_db);
        if (removed > 0) {
            kLogger.info() << "removed" << removed << "approval row(s) of deleted tracks";
        }
        m_entries = loadAll(m_db);
    }
    kLogger.info() << m_entries.size() << "BPM approval row(s)";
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

State Store::state(TrackId id, double bpm) const {
    const auto it = m_entries.constFind(id);
    return stateOf(it == m_entries.constEnd() ? nullptr : &it.value(), bpm);
}

bool Store::setApproved(const QHash<TrackId, double>& bpms, bool approve) {
    if (bpms.isEmpty()) {
        return true;
    }
    if (!storeRows(m_db, bpms, approve, QDateTime::currentDateTime())) {
        return false;
    }
    for (auto it = bpms.constBegin(); it != bpms.constEnd(); ++it) {
        m_entries.insert(it.key(), Entry{it.value(), approve});
    }
    emit changed();
    return true;
}

} // namespace mixxx::bpmapproval
