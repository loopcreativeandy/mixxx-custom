#include "library/stempairfollower.h"

#include <QFutureWatcher>
#include <QSqlError>
#include <QSqlQuery>
#include <QThread>
#include <QTimer>
#include <QtConcurrentRun>

#include "analyzer/analyzerthread.h"
#include "library/bargrid/bargridstore.h"
#include "library/bpmapproval/bpmapproval.h"
#include "library/stemaudioalign.h"
#include "library/stemoriginal.h"
#include "library/trackcollectionmanager.h"
#include "moc_stempairfollower.cpp"
#include "track/keyutils.h"
#include "track/track.h"
#include "util/logger.h"

namespace mixxx::stempair {

namespace {

const mixxx::Logger kLogger("StemPairFollower");

Follower* s_pInstance = nullptr;

/// Grid nudges come in bursts (every click of "beats earlier" is one change);
/// the other half follows once Andy stopped for this long.
constexpr int kDebounceMillis = 1500;
/// Our own copy fires the target's change signals too; those are not his edits.
constexpr int kSuppressMillis = 2000;

QString labelOf(const Track& track) {
    return track.getArtist().isEmpty()
            ? track.getTitle()
            : track.getArtist() + QStringLiteral(" - ") + track.getTitle();
}

} // namespace

bool ensureOffsetTable(const QSqlDatabase& db) {
    QSqlQuery query(db);
    if (!query.exec(QStringLiteral(
                "CREATE TABLE IF NOT EXISTS andy_stem_offset ("
                "stem_id INTEGER NOT NULL, "
                "original_id INTEGER NOT NULL, "
                "offset_s REAL NOT NULL, "
                "correlation REAL NOT NULL, "
                "measured_at TEXT NOT NULL, "
                "PRIMARY KEY (stem_id, original_id))"))) {
        kLogger.warning() << "could not create andy_stem_offset:" << query.lastError().text();
        return false;
    }
    return true;
}

std::optional<double> cachedOffset(const QSqlDatabase& db, TrackId stemId, TrackId originalId) {
    QSqlQuery query(db);
    query.prepare(QStringLiteral(
            "SELECT offset_s FROM andy_stem_offset WHERE stem_id = ? AND original_id = ?"));
    query.addBindValue(stemId.toVariant());
    query.addBindValue(originalId.toVariant());
    if (!query.exec() || !query.next()) {
        return std::nullopt;
    }
    return query.value(0).toDouble();
}

bool storeOffset(const QSqlDatabase& db,
        TrackId stemId,
        TrackId originalId,
        double seconds,
        double correlation) {
    QSqlQuery query(db);
    query.prepare(QStringLiteral(
            "INSERT OR REPLACE INTO andy_stem_offset "
            "(stem_id, original_id, offset_s, correlation, measured_at) "
            "VALUES (?, ?, ?, ?, ?)"));
    query.addBindValue(stemId.toVariant());
    query.addBindValue(originalId.toVariant());
    query.addBindValue(seconds);
    query.addBindValue(correlation);
    query.addBindValue(QDateTime::currentDateTime().toString(Qt::ISODate));
    if (!query.exec()) {
        kLogger.warning() << "could not store the stem offset:" << query.lastError().text();
        return false;
    }
    return true;
}

Snapshot snapshotOf(const Track& track) {
    return Snapshot{track.getBeats(), track.getKeys().getGlobalKey()};
}

bool isOwnGridEdit(const Snapshot& before, const Track& now, bool fromAnalyzer) {
    if (fromAnalyzer || !before.pBeats) {
        return false; // analysis, or the track's very first grid
    }
    const BeatsPointer pNow = now.getBeats();
    return pNow && pNow != before.pBeats;
}

bool isOwnKeyEdit(const Snapshot& before, const Track& now, bool fromAnalyzer) {
    if (fromAnalyzer || before.key == track::io::key::INVALID) {
        return false;
    }
    const auto key = now.getKeys().getGlobalKey();
    return key != track::io::key::INVALID && key != before.key;
}

QList<Pair> loadPairs(const QSqlDatabase& db) {
    bpmapproval::ensureTable(db);
    QSqlQuery query(db);
    if (!query.exec(QStringLiteral(
                "SELECT library.id, track_locations.location, library.artist, "
                "library.title, library.bpm, library.key_id, "
                "andy_bpm_approved.bpm, andy_bpm_approved.approved, "
                "andy_bpm_approved.approved_at "
                "FROM library JOIN track_locations "
                "ON library.location = track_locations.id "
                "LEFT JOIN andy_bpm_approved ON andy_bpm_approved.track_id = library.id "
                "WHERE library.mixxx_deleted = 0 AND track_locations.fs_deleted = 0"))) {
        kLogger.warning() << "could not read the library:" << query.lastError().text();
        return {};
    }
    QHash<TrackId, PairSide> sides;
    QList<TrackId> stems;
    QHash<TrackId, std::pair<QString, QString>> names;
    while (query.next()) {
        PairSide side;
        side.id = TrackId(query.value(0));
        side.location = query.value(1).toString();
        const QString artist = query.value(2).toString();
        const QString title = query.value(3).toString();
        side.label = artist.isEmpty() ? title : artist + QStringLiteral(" - ") + title;
        side.bpm = query.value(4).toDouble();
        side.key = static_cast<track::io::key::ChromaticKey>(query.value(5).toInt());
        side.approved = !query.value(6).isNull() && query.value(7).toInt() != 0 &&
                bpmapproval::sameBpm(query.value(6).toDouble(), side.bpm) && side.bpm > 0;
        side.approvedAt = QDateTime::fromString(query.value(8).toString(), Qt::ISODate);
        sides.insert(side.id, side);
        names.insert(side.id, {artist, title});
        if (stemoriginal::isStemFileLocation(side.location)) {
            stems.append(side.id);
        }
    }
    QList<Pair> pairs;
    for (const TrackId& stemId : std::as_const(stems)) {
        const PairSide& stem = sides[stemId];
        // The lookup only needs location, artist and title.
        const TrackPointer pProbe = Track::newTemporary(stem.location);
        pProbe->setArtist(names[stemId].first);
        pProbe->setTitle(names[stemId].second);
        const TrackId originalId = stemoriginal::findOriginalTrackId(db, *pProbe);
        if (originalId.isValid() && sides.contains(originalId)) {
            pairs.append(Pair{stem, sides[originalId]});
        }
    }
    return pairs;
}

QList<SyncStep> planSync(const QList<Pair>& pairs) {
    QList<SyncStep> steps;
    for (const Pair& pair : pairs) {
        const PairSide& s = pair.stem;
        const PairSide& o = pair.original;
        const bool bpmDiffers = (s.bpm > 0 || o.bpm > 0) && !bpmapproval::sameBpm(s.bpm, o.bpm);
        const bool keyDiffers = (s.key != track::io::key::INVALID ||
                                        o.key != track::io::key::INVALID) &&
                s.key != o.key;
        if (!bpmDiffers && !keyDiffers) {
            continue;
        }
        bool stemWins;
        if (s.approved != o.approved) {
            stemWins = s.approved;
        } else if (s.approved) {
            stemWins = s.approvedAt > o.approvedAt; // the newer approval
        } else {
            stemWins = false; // neither: the original
        }
        // A half without a BPM can't hand over a grid.
        if (bpmDiffers && (stemWins ? s.bpm : o.bpm) <= 0) {
            stemWins = !stemWins;
        }
        const PairSide& winner = stemWins ? s : o;
        const PairSide& loser = stemWins ? o : s;
        SyncStep step;
        step.winner = winner.id;
        step.winnerIsStem = stemWins;
        step.grid = bpmDiffers;
        step.key = keyDiffers && winner.key != track::io::key::INVALID;
        if (!step.grid && !step.key) {
            continue; // only the loser has a key - nothing to hand over
        }
        QStringList what;
        if (step.grid) {
            what << QStringLiteral("%1 -> %2 BPM")
                            .arg(loser.bpm, 0, 'f', 2)
                            .arg(winner.bpm, 0, 'f', 2);
        }
        if (step.key) {
            what << QStringLiteral("key %1 -> %2")
                            .arg(KeyUtils::keyToString(loser.key),
                                    KeyUtils::keyToString(winner.key));
        }
        step.line = QStringLiteral("%1: %2 %3 (%4)")
                            .arg(winner.label,
                                    stemWins ? QStringLiteral("original") : QStringLiteral("stem"),
                                    what.join(QStringLiteral(", ")),
                                    winner.approved ? QStringLiteral("approved on the %1")
                                                              .arg(stemWins ? QStringLiteral("stem")
                                                                            : QStringLiteral("original"))
                                                    : QStringLiteral("original wins"));
        steps.append(step);
    }
    std::sort(steps.begin(), steps.end(), [](const SyncStep& a, const SyncStep& b) {
        return a.line.compare(b.line, Qt::CaseInsensitive) < 0;
    });
    return steps;
}

Follower::Follower(const QSqlDatabase& db,
        TrackCollectionManager* pTrackCollectionManager,
        QObject* pParent)
        : QObject(pParent),
          m_db(db),
          m_pTrackCollectionManager(pTrackCollectionManager),
          m_pDebounce(new QTimer(this)) {
    ensureOffsetTable(m_db);
    m_pDebounce->setSingleShot(true);
    m_pDebounce->setInterval(kDebounceMillis);
    connect(m_pDebounce, &QTimer::timeout, this, &Follower::flushPending);
    s_pInstance = this;
}

Follower::~Follower() {
    if (s_pInstance == this) {
        s_pInstance = nullptr;
    }
}

Follower* Follower::instance() {
    return s_pInstance;
}

void Follower::watchDeck(const QString& group, const TrackPointer& pTrack) {
    auto it = m_decks.find(group);
    if (it != m_decks.end()) {
        disconnect(it->beats);
        disconnect(it->key);
        m_decks.erase(it);
    }
    if (!pTrack || !pTrack->getId().isValid()) {
        return;
    }
    const TrackId id = pTrack->getId();
    // The signal comes from whichever thread changed the track. Only that moment
    // tells an analyzer result apart from Andy's edit, so look at the thread
    // right there and do the rest on the main thread.
    auto handler = [this, id]() {
        const bool fromAnalyzer =
                dynamic_cast<AnalyzerThread*>(QThread::currentThread()) != nullptr;
        QMetaObject::invokeMethod(
                this,
                [this, id, fromAnalyzer]() { onChanged(id, fromAnalyzer); },
                Qt::QueuedConnection);
    };
    Watched watched;
    watched.pTrack = pTrack;
    watched.snapshot = snapshotOf(*pTrack);
    watched.beats = connect(pTrack.get(), &Track::beatsUpdated, this, handler, Qt::DirectConnection);
    watched.key = connect(pTrack.get(), &Track::keyChanged, this, handler, Qt::DirectConnection);
    m_decks.insert(group, watched);
}

bool Follower::isSuppressed(TrackId id) const {
    const auto it = m_suppressUntil.constFind(id);
    return it != m_suppressUntil.constEnd() && QDateTime::currentDateTime() < it.value();
}

void Follower::onChanged(TrackId id, bool fromAnalyzer) {
    for (auto it = m_decks.begin(); it != m_decks.end(); ++it) {
        if (!it->pTrack || it->pTrack->getId() != id) {
            continue;
        }
        const Snapshot before = it->snapshot;
        it->snapshot = snapshotOf(*it->pTrack);
        const bool own = !isSuppressed(id);
        const bool grid = own && isOwnGridEdit(before, *it->pTrack, fromAnalyzer);
        const bool key = own && isOwnKeyEdit(before, *it->pTrack, fromAnalyzer);
        if (grid || key) {
            schedule(it->pTrack, before.pBeats, grid, key);
        }
        return; // the same track on two decks is one track
    }
}

void Follower::userEdited(const TrackPointer& pTrack, const Snapshot& before) {
    if (!pTrack || isSuppressed(pTrack->getId())) {
        return;
    }
    const bool grid = isOwnGridEdit(before, *pTrack, false);
    const bool key = isOwnKeyEdit(before, *pTrack, false);
    if (grid || key) {
        schedule(pTrack, before.pBeats, grid, key);
    }
    // A deck holding it sees the same change - keep its snapshot current so it
    // isn't scheduled twice.
    for (auto& watched : m_decks) {
        if (watched.pTrack == pTrack) {
            watched.snapshot = snapshotOf(*pTrack);
        }
    }
}

void Follower::schedule(const TrackPointer& pTrack, BeatsPointer pBeforeEdit, bool grid, bool key) {
    auto it = m_pending.find(pTrack->getId());
    if (it == m_pending.end()) {
        m_pending.insert(pTrack->getId(), Pending{pTrack, std::move(pBeforeEdit), grid, key});
    } else {
        // Keep the grid from before the whole burst: that's the one that still
        // lines up with the other half.
        it->grid = it->grid || grid;
        it->key = it->key || key;
        if (!it->pBeforeEdit) {
            it->pBeforeEdit = std::move(pBeforeEdit);
        }
    }
    m_pDebounce->start();
}

void Follower::flushPending() {
    const auto pending = std::exchange(m_pending, {});
    for (const auto& p : pending) {
        follow(p.pTrack, p.grid, p.key, true, false, p.pBeforeEdit, true);
    }
}

void Follower::followApproval(const TrackPointerList& tracks, bool gridApproved) {
    for (const auto& pTrack : tracks) {
        if (!pTrack || !pTrack->getBeats()) {
            continue;
        }
        // Approving says "this grid is right" - the other half gets it. A plain
        // BPM approval only needs to copy when the number differs.
        follow(pTrack, true, false, true, gridApproved, pTrack->getBeats(), true);
    }
}

void Follower::follow(const TrackPointer& pSource,
        bool grid,
        bool key,
        bool approve,
        bool gridApproved,
        BeatsPointer pBeforeEdit,
        bool async) {
    if (!pSource || !m_pTrackCollectionManager || (!grid && !key)) {
        return;
    }
    const bool sourceIsStem = stemoriginal::isStemFileLocation(pSource->getLocation());
    const TrackId targetId = stemoriginal::findCounterpartTrackId(m_db,
            *pSource,
            sourceIsStem ? stemoriginal::Counterpart::Original
                         : stemoriginal::Counterpart::Stem);
    if (!targetId.isValid()) {
        return; // no other half in the library
    }
    const TrackPointer pTarget = m_pTrackCollectionManager->getTrackById(targetId);
    if (!pTarget) {
        return;
    }
    if (!grid) {
        apply(pSource, pTarget, false, key, false, false, std::nullopt);
        return;
    }
    const TrackPointer pStem = sourceIsStem ? pSource : pTarget;
    const TrackPointer pOriginal = sourceIsStem ? pTarget : pSource;
    if (const auto cached = cachedOffset(m_db, pStem->getId(), pOriginal->getId())) {
        apply(pSource, pTarget, true, key, approve, gridApproved, directedOffset(*cached, sourceIsStem));
        return;
    }
    // Not measured yet: decode both files (a second or two) and cross-correlate.
    auto finish = [this, pSource, pTarget, pStem, pOriginal, key, approve, gridApproved, sourceIsStem, pBeforeEdit](
                          std::optional<stemaudioalign::AudioOffset> measured) {
        std::optional<double> offset;
        if (measured) {
            storeOffset(m_db,
                    pStem->getId(),
                    pOriginal->getId(),
                    measured->seconds,
                    measured->correlation);
            offset = directedOffset(measured->seconds, sourceIsStem);
        } else if (const BeatsPointer pTargetBeats = pTarget->getBeats();
                pBeforeEdit && pTargetBeats) {
            // The audio didn't match well enough: fall back on how the two grids
            // sat against each other before Andy's edit.
            const double anchor = std::max(0.0, pSource->getDuration() / 2.0);
            if (stemoriginal::tempoIsCompatible(*pBeforeEdit, *pTargetBeats, anchor)) {
                offset = stemoriginal::beatGridTimeOffsetSeconds(
                        *pBeforeEdit, *pTargetBeats, anchor);
            }
        }
        if (!offset) {
            kLogger.warning() << "could not line up" << pSource->getLocation()
                              << "with" << pTarget->getLocation();
            emit notice(tr("%1 couldn't be lined up - grid NOT copied, use Import From "
                           "Original Track - %2")
                                .arg(sourceIsStem ? tr("Original") : tr("Stem"))
                                .arg(labelOf(*pSource)));
        }
        apply(pSource, pTarget, offset.has_value(), key, approve, gridApproved, offset);
    };
    if (!async) {
        finish(stemaudioalign::measureTrackOffset(pOriginal, pStem));
        return;
    }
    auto* pWatcher = new QFutureWatcher<std::optional<stemaudioalign::AudioOffset>>(this);
    connect(pWatcher,
            &QFutureWatcher<std::optional<stemaudioalign::AudioOffset>>::finished,
            this,
            [pWatcher, finish]() {
                finish(pWatcher->result());
                pWatcher->deleteLater();
            });
    pWatcher->setFuture(QtConcurrent::run([pOriginal, pStem]() {
        return stemaudioalign::measureTrackOffset(pOriginal, pStem);
    }));
}

void Follower::apply(const TrackPointer& pSource,
        const TrackPointer& pTarget,
        bool grid,
        bool key,
        bool approve,
        bool gridApproved,
        std::optional<double> offset) {
    m_suppressUntil.insert(pTarget->getId(),
            QDateTime::currentDateTime().addMSecs(kSuppressMillis));
    bool beatsCopied = false;
    bool keyCopied = false;
    if (grid && offset) {
        const auto result = stemoriginal::copyGridToCounterpart(*pTarget, *pSource, *offset, key);
        beatsCopied = result.beatsCopied;
        keyCopied = result.keyCopied;
    } else if (key) {
        keyCopied = stemoriginal::copyKeyToCounterpart(*pTarget, *pSource);
    }
    // Snapshots of decks holding the target: the copy is the new "before".
    for (auto& watched : m_decks) {
        if (watched.pTrack == pTarget) {
            watched.snapshot = snapshotOf(*pTarget);
        }
    }
    if (grid && offset && approve) {
        // Andy's edit / approval = his BPM, on both halves (Ctrl+B pushes both as high).
        if (auto* pStore = bpmapproval::Store::instance()) {
            QHash<TrackId, double> bpms;
            if (pSource->getBpm() > 0) {
                bpms.insert(pSource->getId(), pSource->getBpm());
            }
            if (pTarget->getBpm() > 0) {
                bpms.insert(pTarget->getId(), pTarget->getBpm());
            }
            pStore->setApproved(bpms, true);
        }
        if (gridApproved) {
            bargrid::setGridApproved(pTarget, true);
        }
    }
    if (!beatsCopied && !keyCopied) {
        return;
    }
    const bool targetIsStem = stemoriginal::isStemFileLocation(pTarget->getLocation());
    QStringList what;
    if (beatsCopied) {
        what << tr("%1 BPM").arg(pTarget->getBpm(), 0, 'f', 2);
    }
    if (keyCopied) {
        what << tr("key %1").arg(pTarget->getKeyText());
    }
    kLogger.info() << "followed" << pSource->getLocation() << "->" << pTarget->getLocation()
                   << what;
    emit notice(tr("%1 follows: %2 - %3")
                        .arg(targetIsStem ? tr("Stem") : tr("Original"),
                                what.join(QStringLiteral(", ")),
                                labelOf(*pTarget)));
}

} // namespace mixxx::stempair
