#pragma once

#include <QDateTime>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QPair>
#include <QSet>
#include <QString>
#include <QStringList>

// andy-custom CP152 (TAG_IN_MIXXX_PLAN, Andy 2026-12-03): tag songs directly in Mixxx.
//
// Ctrl+T opens a tag box for the selected songs. On OK the edit is
//  1. applied to the Mixxx library right away (comment / grouping), so the new tags are
//     visible and searchable at once, and
//  2. appended to the OUTBOX (<settings>/track_edits/outbox.jsonl), one entry per song
//     with a unique id. Only the outbox is ever sent to the box (Ctrl+B); the box writes
//     its database first, then the MP3, proves the file, and answers per id. An entry
//     leaves the outbox only when the box confirmed it, and then moves to the archive
//     (<settings>/track_edits/sent/YYYY-MM.jsonl) - it is never deleted.
//
// The local comment / grouping change follows the box's rules (music-tools/tag_edits.py)
// closely, but it is only a preview: after a push the box's own result replaces it.
namespace mixxx::trackedits {

/// What the tag box produced for the selected songs. Unset = unchanged.
struct TagEdit {
    QStringList add;    // tags as typed or completed (list spelling)
    QStringList remove; // tags to drop (from "-tag")
    QString rate;       // "S".."D" -> dated rating <LLL><yyMMdd>, or empty
    QString energy;     // "0".."9" -> hand energy code in GROUPING, or empty

    bool isEmpty() const {
        return add.isEmpty() && remove.isEmpty() && rate.isEmpty() && energy.isEmpty();
    }
};

/// The comma-separated fields of a COMMENT, trimmed, no empties.
QStringList commentFields(const QString& comment);

/// Clawy's machine tags (the 🦞 block, legacy clawy<axis>NN, mix<key>compat, fix<key>):
/// a field is machine when every space-separated piece is. Same idea as
/// MACHINE_TOK_RE in tag_normalize.py. Not shown, not suggested, not removable.
bool isMachineField(const QString& field);

/// Andy's own tags of a comment: everything but the machine block and the generated
/// AndyS<T..> search token.
QStringList handTags(const QString& comment);

/// Union of the hand tags of several songs with the number of songs carrying each,
/// in first-seen order ("Fusion!" 3 of 5).
QList<QPair<QString, int>> handTagCounts(const QStringList& comments);

/// Splits the tag box text: "Pop, -Sad!, Chill" -> add {Pop, Chill}, remove {Sad!}.
/// A bare "-" is ignored; duplicates are dropped.
void parseTagText(const QString& text, QStringList* pAdd, QStringList* pRemove);

/// The list's spelling of a typed tag, matched case-insensitively and with or without
/// the trailing '!' ("pop" -> "Pop!"); the typed text if the list doesn't have it.
/// (The box's transform_field keeps the typed case, "pop" -> "pop!", so Mixxx must send
/// the list spelling.)
QString canonicalTag(const QString& typed, const QStringList& tagList);

/// True if `tag` is in the list (case-insensitive, with or without '!').
bool isKnownTag(const QString& tag, const QStringList& tagList);

/// Closest list tag for a probable typo ("Fusoin!" -> "Fusion!"), or empty when the
/// tag is known or nothing is close enough. Case-insensitive edit distance, '!'
/// ignored; allowed distance 1 for short words, 2 from 6 letters on.
QString didYouMean(const QString& tag, const QStringList& tagList);

/// The hand energy digit of a GROUPING value ("77777 high energy" -> "7"), empty if
/// none (tag_edits.hand_energy).
QString handEnergy(const QString& grouping);

/// The comment after the edit (local preview of tag_edits.new_comment).
/// `date` = yyMMdd for a dated rating.
QString applyToComment(const QString& comment, const TagEdit& edit, const QString& date);

/// The grouping after the edit: hand energy code first ("77777 high energy"),
/// an inferred "NNN🦞energy" dropped (tag_edits.new_grouping).
QString applyToGrouping(const QString& grouping, const QString& energy);

/// One outbox entry = one song's edit, in the box's wire format (POST /api/edits)
/// plus location / artist / title for Mixxx's own use. `relpath` may be empty when
/// boxsync.json is missing; the push fills it in then.
QJsonObject makeOutboxEntry(const TagEdit& edit,
        const QString& location,
        const QString& relpath,
        const QString& artist,
        const QString& title,
        const QString& baseComment,
        const QString& baseGrouping,
        const QDateTime& time);

/// <settings>/track_edits/outbox.jsonl
QString outboxFilePath(const QString& settingsPath);
/// <settings>/track_edits/sent/YYYY-MM.jsonl
QString archiveFilePath(const QString& settingsPath, const QDate& date);

/// Appends entries (one JSON line each) and flushes; false if not written.
bool appendToOutbox(const QString& settingsPath, const QList<QJsonObject>& entries);

/// All outbox entries in order. Unparsable lines are kept aside in *pBadLines (they
/// are never dropped by archiveConfirmed either).
QList<QJsonObject> readOutbox(const QString& settingsPath, QStringList* pBadLines = nullptr);

/// The track locations with at least one entry in the outbox (the "Unsynced" list).
QSet<QString> unsyncedLocations(const QString& settingsPath);

/// Moves the confirmed entries (by id) to the archive of `now`'s month, each with the
/// box's answer under "result", then rewrites the outbox without them (atomically).
/// Archive first: after a crash in between, an entry is in both places, and sending it
/// again is harmless (the box dedups by id). Returns the number moved, -1 on error
/// (nothing removed from the outbox then).
int archiveConfirmed(const QString& settingsPath,
        const QHash<QString, QJsonObject>& confirmedResultsById,
        const QDateTime& now);

struct NewPlace {
    QString location;
    QString relpath;
};

/// CP239: files that moved, by drivestems::pathKey(old location). Their waiting entries get
/// the new place, everything else in the outbox stays byte for byte. False if not written.
bool moveOutboxPaths(const QString& settingsPath, const QHash<QString, NewPlace>& newPlaces);

} // namespace mixxx::trackedits
