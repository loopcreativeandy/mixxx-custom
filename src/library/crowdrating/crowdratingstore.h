#pragma once

#include <QDateTime>
#include <QHash>
#include <QList>
#include <QObject>
#include <QSqlDatabase>
#include <QString>

#include "track/trackid.h"

class Track;

/// andy-custom CP205 (IDEA-30/31): crowd ratings readable by Mixxx itself.
///
/// The live-session JSONL stays the full log. Next to it every rating also goes
/// into our OWN table (Andy's DB rule 2026-12-05: own `andy_` tables are fine,
/// official tables are never touched):
///   andy_crowd_ratings(id INTEGER PRIMARY KEY AUTOINCREMENT,
///                      track_id INTEGER NOT NULL, pos_s REAL (NULL = menu rating),
///                      level INTEGER NOT NULL (-2..2), event TEXT, style TEXT,
///                      t TEXT NOT NULL)
/// Created with CREATE TABLE IF NOT EXISTS - not in schema.xml, no schema version
/// bump. The waveform overview draws a mark at every rating with a position.
namespace mixxx::crowdrating {

/// ++ / + / 0 / - / --, as stored in the table.
enum class Level {
    MinusMinus = -2,
    Minus = -1,
    Neutral = 0,
    Plus = 1,
    PlusPlus = 2,
};

/// Song time within which a new press on the same load replaces the previous
/// rating (a correction, IDEA-30).
constexpr double kReplaceWindowSecs = 20.0;
/// Pressing the same + / - again this fast (wall clock) upgrades it to ++ / --.
constexpr qint64 kDoublePressMillis = 2000;

/// The previous press on the same deck load (none = !valid).
struct PreviousPress {
    bool valid = false;
    Level level = Level::Neutral;
    Level pressed = Level::Neutral; // the key pressed (+, -, 0) before any upgrade
    double posS = -1;               // < 0 = unknown
    qint64 wallMs = 0;
};

struct PressDecision {
    Level level = Level::Neutral;
    bool replacesPrevious = false;
};

/// The rule for a rating press `pressed` (+, - or 0) at song position `posS`
/// (< 0 = unknown) and wall time `wallMs`:
/// - same + (or -) as the previous press within kDoublePressMillis → ++ (--),
///   replacing the previous one;
/// - otherwise a press within kReplaceWindowSecs song time of the previous one
///   replaces it (the latest press wins);
/// - otherwise a new rating.
PressDecision decidePress(const PreviousPress& previous,
        Level pressed,
        double posS,
        qint64 wallMs);

/// Stronger level for the double press; Neutral stays Neutral.
Level upgraded(Level pressed);

/// "plus2" / "plus" / "neutral" / "minus" / "minus2" (JSONL kinds; the three
/// old ones unchanged).
QString kindName(Level level);
/// Inverse of kindName(); false for anything else (play, session_start, ...).
bool levelFromKind(const QString& kind, Level* pLevel);
/// [ChannelN],crowd_rating value: 1 +, 2 -, 3 neutral (as before), 4 ++, 5 --.
double tintValue(Level level);
/// Short sign for toasts / tooltips: "++", "+", "0", "-", "--".
QString sign(Level level);

struct Mark {
    qint64 id = -1;
    double posS = -1; // < 0 = no position (menu rating)
    Level level = Level::Neutral;
    QString event;
    QString style;
    QDateTime time;
};

bool ensureTable(const QSqlDatabase& db);

/// Cache + writer, owned by Library, main thread only.
class Store : public QObject {
    Q_OBJECT
  public:
    Store(const QSqlDatabase& db, QObject* pParent = nullptr);
    ~Store() override;

    /// nullptr before Library made one (tests, early startup).
    static Store* instance();

    /// All ratings of the track (loaded on first use, then cached).
    QList<Mark> marks(TrackId trackId);
    /// Inserts a rating; returns its id (-1 on error).
    qint64 add(TrackId trackId,
            double posS,
            Level level,
            const QString& event,
            const QString& style,
            const QDateTime& time);
    /// Deletes one rating (a replaced press).
    bool remove(TrackId trackId, qint64 id);

    /// CP223: a stem file and its original are one song, so a rating on one
    /// half shows on both. The other half's id, invalid if there is none.
    /// A query over the library: ask once per load, not while painting.
    TrackId otherHalf(const Track& track) const;
    /// The ratings of both tracks in order of time; `otherHalf` may be invalid.
    /// (The halves are offset by 24-120 ms: not visible, positions stay as is.)
    QList<Mark> songMarks(TrackId trackId, TrackId otherHalf);
    /// All ratings of `from` now belong to `to` (a retired duplicate stem).
    /// Returns their number, -1 on error.
    int moveAll(TrackId from, TrackId to);

  signals:
    void changed(TrackId trackId);

  private:
    QSqlDatabase m_db;
    QHash<TrackId, QList<Mark>> m_cache;
};

} // namespace mixxx::crowdrating
