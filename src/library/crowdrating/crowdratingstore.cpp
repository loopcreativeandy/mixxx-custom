#include "library/crowdrating/crowdratingstore.h"

#include <QSqlError>
#include <algorithm>
#include <QSqlQuery>
#include <cmath>

#include "moc_crowdratingstore.cpp"
#include "library/stemoriginal.h"
#include "track/track.h"
#include "util/assert.h"
#include "util/logger.h"

namespace mixxx::crowdrating {

namespace {

const mixxx::Logger kLogger("CrowdRatingStore");

Store* s_pInstance = nullptr;

Level levelFromInt(int value) {
    return static_cast<Level>(std::clamp(value, -2, 2));
}

} // namespace

Level upgraded(Level pressed) {
    switch (pressed) {
    case Level::Plus:
    case Level::PlusPlus:
        return Level::PlusPlus;
    case Level::Minus:
    case Level::MinusMinus:
        return Level::MinusMinus;
    case Level::Neutral:
        return Level::Neutral;
    }
    return pressed;
}

PressDecision decidePress(const PreviousPress& previous,
        Level pressed,
        double posS,
        qint64 wallMs) {
    PressDecision decision;
    decision.level = pressed;
    if (!previous.valid) {
        return decision;
    }
    const bool samePlusMinus = pressed != Level::Neutral && previous.pressed == pressed;
    if (samePlusMinus && wallMs - previous.wallMs >= 0 &&
            wallMs - previous.wallMs <= kDoublePressMillis) {
        decision.level = upgraded(pressed);
        decision.replacesPrevious = true;
        return decision;
    }
    if (posS >= 0 && previous.posS >= 0 &&
            std::abs(posS - previous.posS) <= kReplaceWindowSecs) {
        decision.replacesPrevious = true;
    }
    return decision;
}

QString kindName(Level level) {
    switch (level) {
    case Level::PlusPlus:
        return QStringLiteral("plus2");
    case Level::Plus:
        return QStringLiteral("plus");
    case Level::Neutral:
        return QStringLiteral("neutral");
    case Level::Minus:
        return QStringLiteral("minus");
    case Level::MinusMinus:
        return QStringLiteral("minus2");
    }
    return QString();
}

bool levelFromKind(const QString& kind, Level* pLevel) {
    for (const Level level : {Level::PlusPlus,
                 Level::Plus,
                 Level::Neutral,
                 Level::Minus,
                 Level::MinusMinus}) {
        if (kind == kindName(level)) {
            *pLevel = level;
            return true;
        }
    }
    return false;
}

double tintValue(Level level) {
    switch (level) {
    case Level::Plus:
        return 1;
    case Level::Minus:
        return 2;
    case Level::Neutral:
        return 3;
    case Level::PlusPlus:
        return 4;
    case Level::MinusMinus:
        return 5;
    }
    return 0;
}

QString sign(Level level) {
    switch (level) {
    case Level::PlusPlus:
        return QStringLiteral("++");
    case Level::Plus:
        return QStringLiteral("+");
    case Level::Neutral:
        return QStringLiteral("0");
    case Level::Minus:
        return QStringLiteral("-");
    case Level::MinusMinus:
        return QStringLiteral("--");
    }
    return QString();
}

bool ensureTable(const QSqlDatabase& db) {
    QSqlQuery query(db);
    if (!query.exec(QStringLiteral(
                "CREATE TABLE IF NOT EXISTS andy_crowd_ratings ("
                "id INTEGER PRIMARY KEY AUTOINCREMENT, "
                "track_id INTEGER NOT NULL, "
                "pos_s REAL, "
                "level INTEGER NOT NULL, "
                "event TEXT, "
                "style TEXT, "
                "t TEXT NOT NULL)"))) {
        kLogger.warning() << "could not create andy_crowd_ratings:" << query.lastError().text();
        return false;
    }
    if (!query.exec(QStringLiteral(
                "CREATE INDEX IF NOT EXISTS andy_crowd_ratings_track "
                "ON andy_crowd_ratings (track_id)"))) {
        kLogger.warning() << "could not index andy_crowd_ratings:" << query.lastError().text();
    }
    return true;
}

Store::Store(const QSqlDatabase& db, QObject* pParent)
        : QObject(pParent),
          m_db(db) {
    DEBUG_ASSERT(!s_pInstance);
    s_pInstance = this;
    ensureTable(m_db);
}

Store::~Store() {
    if (s_pInstance == this) {
        s_pInstance = nullptr;
    }
}

// static
Store* Store::instance() {
    return s_pInstance;
}

QList<Mark> Store::marks(TrackId trackId) {
    if (!trackId.isValid()) {
        return {};
    }
    const auto it = m_cache.constFind(trackId);
    if (it != m_cache.constEnd()) {
        return it.value();
    }
    QList<Mark> marks;
    QSqlQuery query(m_db);
    query.prepare(QStringLiteral(
            "SELECT id, pos_s, level, event, style, t FROM andy_crowd_ratings "
            "WHERE track_id = :id ORDER BY t"));
    query.bindValue(QStringLiteral(":id"), trackId.toVariant());
    if (!query.exec()) {
        kLogger.warning() << "could not read andy_crowd_ratings:" << query.lastError().text();
    } else {
        while (query.next()) {
            Mark mark;
            mark.id = query.value(0).toLongLong();
            mark.posS = query.value(1).isNull() ? -1 : query.value(1).toDouble();
            mark.level = levelFromInt(query.value(2).toInt());
            mark.event = query.value(3).toString();
            mark.style = query.value(4).toString();
            mark.time = QDateTime::fromString(query.value(5).toString(), Qt::ISODateWithMs);
            marks.append(mark);
        }
    }
    m_cache.insert(trackId, marks);
    return marks;
}

qint64 Store::add(TrackId trackId,
        double posS,
        Level level,
        const QString& event,
        const QString& style,
        const QDateTime& time) {
    if (!trackId.isValid()) {
        return -1;
    }
    QSqlQuery query(m_db);
    query.prepare(QStringLiteral(
            "INSERT INTO andy_crowd_ratings (track_id, pos_s, level, event, style, t) "
            "VALUES (:track, :pos, :level, :event, :style, :t)"));
    query.bindValue(QStringLiteral(":track"), trackId.toVariant());
    query.bindValue(QStringLiteral(":pos"), posS >= 0 ? QVariant(posS) : QVariant());
    query.bindValue(QStringLiteral(":level"), static_cast<int>(level));
    query.bindValue(QStringLiteral(":event"), event);
    query.bindValue(QStringLiteral(":style"), style);
    query.bindValue(QStringLiteral(":t"), time.toString(Qt::ISODateWithMs));
    if (!query.exec()) {
        kLogger.warning() << "could not store a crowd rating:" << query.lastError().text();
        return -1;
    }
    const qint64 id = query.lastInsertId().toLongLong();
    m_cache.remove(trackId); // reload on the next read
    emit changed(trackId);
    return id;
}

bool Store::remove(TrackId trackId, qint64 id) {
    if (id < 0) {
        return false;
    }
    QSqlQuery query(m_db);
    query.prepare(QStringLiteral("DELETE FROM andy_crowd_ratings WHERE id = :id"));
    query.bindValue(QStringLiteral(":id"), id);
    if (!query.exec()) {
        kLogger.warning() << "could not delete a crowd rating:" << query.lastError().text();
        return false;
    }
    m_cache.remove(trackId);
    emit changed(trackId);
    return true;
}

TrackId Store::otherHalf(const Track& track) const {
    return stemoriginal::findCounterpartTrackId(m_db,
            track,
            stemoriginal::isStemFileLocation(track.getLocation())
                    ? stemoriginal::Counterpart::Original
                    : stemoriginal::Counterpart::Stem);
}

QList<Mark> Store::songMarks(TrackId trackId, TrackId otherHalf) {
    QList<Mark> all = marks(trackId);
    if (!otherHalf.isValid() || otherHalf == trackId) {
        return all;
    }
    all.append(marks(otherHalf));
    std::stable_sort(all.begin(), all.end(), [](const Mark& lhs, const Mark& rhs) {
        return lhs.time < rhs.time;
    });
    return all;
}

int Store::moveAll(TrackId from, TrackId to) {
    if (!from.isValid() || !to.isValid() || from == to) {
        return 0;
    }
    QSqlQuery query(m_db);
    query.prepare(QStringLiteral(
            "UPDATE andy_crowd_ratings SET track_id = :to WHERE track_id = :from"));
    query.bindValue(QStringLiteral(":to"), to.toVariant());
    query.bindValue(QStringLiteral(":from"), from.toVariant());
    if (!query.exec()) {
        kLogger.warning() << "could not move crowd ratings:" << query.lastError().text();
        return -1;
    }
    const int moved = query.numRowsAffected();
    if (moved > 0) {
        m_cache.remove(from);
        m_cache.remove(to);
        emit changed(from);
        emit changed(to);
    }
    return moved;
}

} // namespace mixxx::crowdrating
