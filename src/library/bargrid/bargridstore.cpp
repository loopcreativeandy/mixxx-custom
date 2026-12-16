#include "library/bargrid/bargridstore.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QSqlError>
#include <QSqlQuery>
#include <functional>
#include <optional>

#include "library/bpmapproval/bpmapproval.h"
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

namespace {
/// One-off DB migrations (CP192, energy markers): `body` runs once per
/// database inside a transaction; the flag row goes into the own table
/// andy_migrations (CREATE IF NOT EXISTS). Returns body's count, 0 when already
/// done, -1 on error (rolled back, retried next start).
int runMigrationOnce(const QSqlDatabase& db,
        const QString& name,
        const std::function<int(const QSqlDatabase&)>& body) {
    QSqlQuery query(db);
    if (!query.exec(QStringLiteral(
                // No PRIMARY KEY: its sqlite_autoindex_* would not carry the andy_ prefix.
                "CREATE TABLE IF NOT EXISTS andy_migrations ("
                "name TEXT NOT NULL, done_at TEXT NOT NULL)"))) {
        kLogger.warning() << "could not create andy_migrations:" << query.lastError().text();
        return -1;
    }
    query.prepare(QStringLiteral("SELECT 1 FROM andy_migrations WHERE name = :name"));
    query.bindValue(QStringLiteral(":name"), name);
    if (!query.exec()) {
        kLogger.warning() << "andy_migrations lookup failed:" << query.lastError().text();
        return -1;
    }
    if (query.next()) {
        return 0;
    }
    QSqlDatabase txDb = db;
    if (!txDb.transaction()) {
        kLogger.warning() << name << "migration: no transaction";
        return -1;
    }
    const int changed = body(db);
    if (changed < 0) {
        txDb.rollback();
        return -1;
    }
    QSqlQuery flag(db);
    flag.prepare(QStringLiteral(
            "INSERT INTO andy_migrations (name, done_at) VALUES (:name, :time)"));
    flag.bindValue(QStringLiteral(":name"), name);
    flag.bindValue(QStringLiteral(":time"),
            QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
    if (!flag.exec() || !txDb.commit()) {
        kLogger.warning() << name << "migration flag failed:" << flag.lastError().text();
        txDb.rollback();
        return -1;
    }
    return changed;
}

/// Applies `changes` (cue id → value) to one `cues` column. False on error.
bool updateCues(const QSqlDatabase& db,
        const QString& column,
        const QList<QPair<QVariant, QVariant>>& changes) {
    QSqlQuery update(db);
    update.prepare(QStringLiteral("UPDATE cues SET %1 = :value WHERE id = :id").arg(column));
    for (const auto& change : changes) {
        update.bindValue(QStringLiteral(":value"), change.second);
        update.bindValue(QStringLiteral(":id"), change.first);
        if (!update.exec()) {
            kLogger.warning() << "cue migration update failed:" << update.lastError().text();
            return false;
        }
    }
    return true;
}
} // namespace

int migrateMarkerSymbols(const QSqlDatabase& db) {
    const int changed = runMigrationOnce(db,
            QStringLiteral("cp192_marker_symbols"),
            [](const QSqlDatabase& db) {
                // ❶ U+2776, Ⓟ U+24C5 - instr() narrows it down, migratedMarkerLabel decides.
                QSqlQuery select(db);
                if (!select.exec(QStringLiteral(
                            "SELECT id, label FROM cues WHERE instr(label, char(10102)) > 0 "
                            "OR instr(label, char(9413)) > 0"))) {
                    kLogger.warning() << "marker symbol migration select failed:"
                                      << select.lastError().text();
                    return -1;
                }
                QList<QPair<QVariant, QVariant>> changes;
                while (select.next()) {
                    const QString label = select.value(1).toString();
                    const QString migrated = migratedMarkerLabel(label);
                    if (migrated != label) {
                        changes.append({select.value(0), migrated});
                    }
                }
                return updateCues(db, QStringLiteral("label"), changes)
                        ? static_cast<int>(changes.size())
                        : -1;
            });
    if (changed > 0) {
        kLogger.info() << "CP192 marker symbols: relabelled" << changed
                       << "cue(s) (downbeat ❶ → ↓, ONE Ⓟ → ❶)";
    }
    return changed;
}

int migrateEnergyMarkerColours(const QSqlDatabase& db) {
    const int changed = runMigrationOnce(db,
            QStringLiteral("energy_marker_colours"),
            [](const QSqlDatabase& db) {
                QSqlQuery select(db);
                if (!select.exec(QStringLiteral(
                            "SELECT id, label, color FROM cues WHERE label IS NOT NULL "
                            "AND label <> ''"))) {
                    kLogger.warning() << "marker colour migration select failed:"
                                      << select.lastError().text();
                    return -1;
                }
                QList<QPair<QVariant, QVariant>> changes;
                while (select.next()) {
                    const auto color = mixxx::RgbColor::fromQVariant(select.value(2));
                    if (!color) {
                        continue;
                    }
                    if (const auto wanted =
                                    recolouredMarker(select.value(1).toString(), *color)) {
                        changes.append({select.value(0),
                                mixxx::RgbColor::toQVariant(*wanted)});
                    }
                }
                return updateCues(db, QStringLiteral("color"), changes)
                        ? static_cast<int>(changes.size())
                        : -1;
            });
    if (changed > 0) {
        kLogger.info() << "energy markers: recoloured" << changed
                       << "typed cue(s) (ONE/start pink, drop purple, voice over ONE)";
    }
    return changed;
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
    // CP192: before anything reads cue labels (marker warnings, tracks).
    migrateMarkerSymbols(m_db);
    migrateEnergyMarkerColours(m_db);
    if (ensureTable(m_db)) {
        const int removed = removeOrphans(m_db);
        if (removed > 0) {
            kLogger.info() << "removed" << removed << "bar grid row(s) of deleted tracks";
        }
        m_rows = loadAll(m_db);
    }
    m_markers = loadMarkerWarnings(m_db);
    kLogger.info() << m_rows.size() << "bar grid row(s)," << m_markers.size()
                   << "track(s) with key/tempo-change markers";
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

MarkerMap loadMarkerWarnings(const QSqlDatabase& db) {
    MarkerMap markers;
    // Read-only look at the official cues table (hotcues = type 1; position is in
    // engine samples = 2 per frame).
    QSqlQuery query(db);
    query.setForwardOnly(true);
    if (!query.exec(QStringLiteral(
                "SELECT cues.track_id, cues.label, cues.position, library.samplerate "
                "FROM cues JOIN library ON library.id = cues.track_id "
                "WHERE cues.type = 1 AND cues.label <> ''"))) {
        kLogger.warning() << "loading marker hotcues failed:" << query.lastError();
        return markers;
    }
    while (query.next()) {
        const QString label = query.value(1).toString();
        const QList<MarkerKind> kinds = markerKindsOf(label);
        const bool key = kinds.contains(MarkerKind::KeyChange);
        const bool tempo = kinds.contains(MarkerKind::TempoChange);
        // AUTO MARKERS (CP181): an unchecked auto marker is still "to do".
        if ((!key && !tempo) || label.startsWith(kUncheckedMark)) {
            continue;
        }
        const TrackId id(query.value(0));
        const double sampleRate = query.value(3).toDouble();
        const double seconds = sampleRate > 0
                ? audio::FramePos::fromEngineSamplePos(query.value(2).toDouble()).value() /
                        sampleRate
                : 0.0;
        Warnings& w = markers[id];
        if (key) {
            w.keyChangeSeconds.append(seconds);
        }
        if (tempo) {
            w.tempoChangeSeconds.append(seconds);
        }
    }
    return markers;
}

Warnings Store::warnings(TrackId id, const QString& comment, double bpm) const {
    Warnings w;
    const auto live = m_live.constFind(id);
    if (live != m_live.constEnd()) {
        w = live.value();
    } else {
        const auto marked = m_markers.constFind(id);
        if (marked != m_markers.constEnd()) {
            w.keyChangeSeconds = marked->keyChangeSeconds;
            w.tempoChangeSeconds = marked->tempoChangeSeconds;
        }
        // Not loaded since start: the row's approval, cross-checked against the
        // approved BPM (a BPM change from elsewhere drops it); irregular = what it
        // was at approval (it's part of the approved fingerprint).
        const Row* pRow = row(id);
        if (pRow && pRow->approved && pRow->mode == Mode::Bars) {
            const auto* pBpm = mixxx::bpmapproval::Store::instance();
            w.gridApproved = !pBpm || pBpm->isApproved(id, bpm);
            w.irregular = w.gridApproved && sigIrregular(pRow->gridSig);
        } else if (pRow && pRow->approved) {
            // Not 4/4: approved = BPM + plain grid (no ONEs → never irregular)
            const auto* pBpm = mixxx::bpmapproval::Store::instance();
            w.gridApproved = !pBpm || pBpm->isApproved(id, bpm);
        }
    }
    // Tags always from the current comment (the library column is the truth).
    w.keyChangeTag = hasKeyChangeTag(comment);
    w.tempoChangeTag = hasTempoChangeTag(comment);
    return w;
}

void Store::noteLive(TrackId id, const Warnings& warnings) {
    if (!id.isValid()) {
        return;
    }
    Warnings stored = warnings;
    stored.keyChangeTag = false; // tags come from the comment at paint time
    stored.tempoChangeTag = false;
    const auto it = m_live.constFind(id);
    if (it != m_live.constEnd() && sameWarnings(it.value(), stored)) {
        return;
    }
    m_live.insert(id, stored);
    emit warningsChanged(id);
}

QList<TrackId> Store::tracksMatching(PlaylistRule rule) const {
    QList<TrackId> ids;
    QSqlQuery query(m_db);
    query.setForwardOnly(true);
    if (!query.exec(QStringLiteral("SELECT id, comment, bpm FROM library"))) {
        kLogger.warning() << "smart-playlist rule query failed:" << query.lastError();
        return ids;
    }
    while (query.next()) {
        const TrackId id(query.value(0));
        const Warnings w = warnings(id, query.value(1).toString(), query.value(2).toDouble());
        const Row* pRow = row(id);
        const bool withOnes = pRow && pRow->mode == Mode::Bars;
        if (matchesPlaylistRule(rule, w, withOnes)) {
            ids.append(id);
        }
    }
    return ids;
}

bool sameWarnings(const Warnings& a, const Warnings& b) {
    return a.keyChangeTag == b.keyChangeTag && a.tempoChangeTag == b.tempoChangeTag &&
            a.keyChangeSeconds == b.keyChangeSeconds &&
            a.tempoChangeSeconds == b.tempoChangeSeconds &&
            a.gridApproved == b.gridApproved && a.irregular == b.irregular;
}

namespace {
Warnings warningsFromBars(const TrackBars& bars, const Track& track) {
    Warnings w;
    w.gridApproved = bars.approved;
    w.irregular = bars.approved && bars.irregular;
    w.keyChangeTag = hasKeyChangeTag(track.getComment());
    w.tempoChangeTag = hasTempoChangeTag(track.getComment());
    addMarkerWarnings(&w, track.getCuePoints(), track.getSampleRate().toDouble());
    return w;
}
} // namespace

Warnings warningsForTrack(const Track& track) {
    return warningsFromBars(barsForTrack(track), track);
}

bool trackMatchesPlaylistRule(PlaylistRule rule, const Track& track) {
    const TrackBars bars = barsForTrack(track);
    return matchesPlaylistRule(rule,
            warningsFromBars(bars, track),
            bars.resolved.mode == Mode::Bars);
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
    bars.phraseIrregular = bars.counter.isPhraseIrregular();
    bars.sig = fingerprint(*pBeats, bars.resolved, bars.counter);
    bars.approved = pRow && pRow->approved && sigBase(pRow->gridSig) == bars.sig;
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

void keepOneAt(const TrackPointer& pTrack, audio::FramePos position) {
    postEdit(
            pTrack,
            [position](const Row* pRow, const TrackBars&) {
                return rowWithSoftOne(pRow, position);
            },
            "IDEA-43 ONE kept where hotcue 1 was, track");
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
        return approve ? rowApproved(pRow, bars.resolved, bars.sig, bars.irregular)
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
