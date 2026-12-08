#pragma once

#include <QList>
#include <QString>
#include <QStringList>

#include "library/stemoriginal.h"
#include "track/trackid.h"

class QSqlDatabase;

/// andy-custom CP193 (Andy 2026-12-08): some songs have TWO stem files - an
/// old one made with another tool and a newer one. An original only ever follows ONE stem, so edits got lost
/// between the three files. Library -> "Retire Duplicate Stems..." keeps the
/// newest stem per original and retires the others:
/// - the old stem's hotcues the original lacks go to the original and the kept
///   stem (a longer marker label on the same cue too, e.g. old "↓Ⓒ" vs "Ⓒ");
/// - the old stem's playlist / crate entries become the kept stem (history
///   stays); plays and rating are added to the kept stem;
/// - the old stem is HIDDEN (never purged) and its file MOVED into
///   "<parent>/retiredStems/<library folder>/..." - outside every library folder,
///   so a rescan doesn't bring it back. Andy moves that folder out himself.
/// A song with a real conflict (old cue on a slot used differently, BPMs
/// differ) is left alone and listed.
namespace mixxx::stemretire {

/// One old stem to retire.
struct RetirePlan {
    TrackId original;
    TrackId keep;   // the newest stem of the original - stays
    TrackId retire; // the older stem - hidden, file archived
    QString label;  // "Artist - Title" of the original
    QString keepLocation;
    QString retireLocation;
    /// Slots (0-15) copied old stem -> original, then original -> kept stem.
    QList<int> toOriginal;
    /// Why the song is skipped; empty = ready.
    QStringList conflicts;
    QString line; // for the preview list

    bool ready() const {
        return conflicts.isEmpty();
    }
};

/// The cue merge for one old stem (pure, banks are time based). Positions
/// within `toleranceSeconds` count as the same place (codec delay).
/// - old cue already on the original (any slot, same type and place): nothing,
///   unless the old label is LONGER and contains the original's (Andy's newer
///   marker edit) - then that slot is copied over;
/// - old cue's slot empty on the original and empty/same on the kept stem: copied;
/// - otherwise (slot used differently, labels differ both ways): a conflict.
/// BPMs that differ (both set, more than 0.05 apart) are a conflict.
void planCues(RetirePlan* pPlan,
        const stemoriginal::HotcueBank& original,
        const stemoriginal::HotcueBank& keep,
        const stemoriginal::HotcueBank& retire,
        double originalBpm,
        double retireBpm,
        double toleranceSeconds);

/// Every original with two or more stems: the newest-added stem stays, each
/// other one gets a plan. Sorted: ready ones by song, then the conflicts.
QList<RetirePlan> planRetirements(const QSqlDatabase& db);

/// Where the file at `location` goes: `<parent of its library folder>/
/// retiredStems/<library folder name>/<path below the library folder>`.
/// Empty (and `pError` set) when the file is in no library folder or the
/// archive would itself be inside a library folder.
QString archivePathFor(const QString& location,
        const QStringList& libraryDirs,
        QString* pError = nullptr);

} // namespace mixxx::stemretire
