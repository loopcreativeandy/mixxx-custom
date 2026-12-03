#include <gtest/gtest.h>

#include <QJsonArray>
#include <QJsonDocument>
#include <QString>

#include "library/boxsync/boxsync.h"

// Audit 2026-11-27, F1: a file the box offers is only ever written inside the
// library folder, and only if it is an audio file. Anything else is skipped.

namespace {

const QString kRoot = QStringLiteral("C:/Users/someone/Music/Library");

QString inside(const char* relpath) {
    return boxsync::localPathInside(kRoot, QString::fromUtf8(relpath));
}

TEST(BoxSyncPathTest, PlainRelpathLandsInsideTheLibrary) {
    EXPECT_EQ(kRoot + QStringLiteral("/Zouk/Artist - Title.mp3"), inside("Zouk/Artist - Title.mp3"));
    EXPECT_EQ(kRoot + QStringLiteral("/a/b/Song.FLAC"), inside("a/b/Song.FLAC"));
    // Dots inside names are fine.
    EXPECT_EQ(kRoot + QStringLiteral("/Mr. X/Feat. Y - Vol. 2.m4a"),
            inside("Mr. X/Feat. Y - Vol. 2.m4a"));
    EXPECT_EQ(kRoot + QStringLiteral("/Song.opus"), inside("Song.opus"));
}

TEST(BoxSyncPathTest, TraversalIsRejected) {
    for (const char* relpath : {"../x.mp3",
                 "a/../../x.mp3",
                 "../../AppData/Roaming/Microsoft/Windows/Start Menu/Programs/Startup/x.mp3",
                 "a/../b.mp3",
                 "./b.mp3",
                 "a/./b.mp3",
                 "a/.../b.mp3",
                 "a/.. /b.mp3",
                 "a//b.mp3",
                 "a/b.mp3/"}) {
        EXPECT_TRUE(inside(relpath).isEmpty()) << relpath;
    }
}

TEST(BoxSyncPathTest, AbsoluteAndWindowsTricksAreRejected) {
    for (const char* relpath : {"/etc/x.mp3",
                 "C:/Windows/x.mp3",
                 "C:x.mp3",
                 "..\\..\\x.mp3",
                 "a\\b.mp3",
                 "song.mp3:stream",
                 ""}) {
        EXPECT_TRUE(inside(relpath).isEmpty()) << relpath;
    }
}

TEST(BoxSyncPathTest, OnlyAudioFilesComeDown) {
    for (const char* relpath : {"Startup/x.cmd",
                 "a/x.mp3.cmd",
                 "a/x.exe",
                 "a/x.lnk",
                 "a/noextension",
                 "a/.mp3"}) {
        EXPECT_TRUE(inside(relpath).isEmpty()) << relpath;
    }
    for (const char* relpath : {"a/x.mp3", "a/x.wav", "a/x.ogg", "a/x.aiff", "a/x.aif"}) {
        EXPECT_FALSE(inside(relpath).isEmpty()) << relpath;
    }
}

TEST(BoxSyncPathTest, LibraryAtADriveRoot) {
    EXPECT_EQ(QStringLiteral("D:/Zouk/x.mp3"),
            boxsync::localPathInside(QStringLiteral("D:"), QStringLiteral("Zouk/x.mp3")));
    EXPECT_EQ(QStringLiteral("D:/Zouk/x.mp3"),
            boxsync::localPathInside(QStringLiteral("D:/"), QStringLiteral("Zouk/x.mp3")));
    EXPECT_TRUE(boxsync::localPathInside(QString(), QStringLiteral("Zouk/x.mp3")).isEmpty());
}

// CP153 push-first: the outbox entry as the box takes it.
QJsonObject outboxEntry(const QString& relpath, const QString& location) {
    return QJsonDocument::fromJson(QString::fromUtf8(
            R"({"id": "0b6f6f0e-1d1c-4a39-9f43-2a1b3c4d5e6f", "relpath": "%1", "location": "%2",
                "artist": "A", "title": "T", "time": "2026-12-03T09:20:00", "source": "mixxx",
                "add": ["Pop!"], "remove": [], "rates": {"261203": "A"}, "energy": "7",
                "base_comment": "Fusion!", "base_grouping": ""})")
                    .arg(relpath, location)
                    .toUtf8())
            .object();
}

TEST(BoxSyncPushTest, WireEntryKeepsOnlyTheKeysTheBoxKnows) {
    const QJsonObject wire = boxsync::wireEntry(
            outboxEntry(QStringLiteral("2026/x.mp3"), kRoot + QStringLiteral("/2026/x.mp3")),
            kRoot);
    QStringList keys = wire.keys();
    keys.sort();
    // = a subset of tagdb.EDIT_KEYS: the box rejects any other key
    EXPECT_EQ(QStringList({QStringLiteral("add"),
                      QStringLiteral("base_comment"),
                      QStringLiteral("base_grouping"),
                      QStringLiteral("energy"),
                      QStringLiteral("id"),
                      QStringLiteral("rates"),
                      QStringLiteral("relpath"),
                      QStringLiteral("remove"),
                      QStringLiteral("time")}),
            keys);
    EXPECT_EQ(QStringLiteral("2026/x.mp3"), wire.value(QStringLiteral("relpath")).toString());
    EXPECT_EQ(QStringLiteral("A"),
            wire.value(QStringLiteral("rates")).toObject().value(QStringLiteral("261203")).toString());
}

TEST(BoxSyncPushTest, WireEntryFillsAnEmptyRelpathFromTheLocation) {
    const QJsonObject wire = boxsync::wireEntry(
            outboxEntry(QString(), kRoot + QStringLiteral("/Zouk/y.mp3")), kRoot);
    EXPECT_EQ(QStringLiteral("Zouk/y.mp3"), wire.value(QStringLiteral("relpath")).toString());
    // outside library_root: can't be sent
    EXPECT_TRUE(boxsync::wireEntry(outboxEntry(QString(), QStringLiteral("C:/Other/y.mp3")), kRoot)
                        .isEmpty());
    // no id: never sent
    QJsonObject noId = outboxEntry(QStringLiteral("2026/x.mp3"), QString());
    noId.remove(QStringLiteral("id"));
    EXPECT_TRUE(boxsync::wireEntry(noId, kRoot).isEmpty());
}

TEST(BoxSyncPushTest, OnlyConfirmedIdsMayLeaveTheOutbox) {
    const QJsonObject answer = QJsonDocument::fromJson(QByteArrayLiteral(R"({"rev": 9, "results": [
        {"id": "ok-000001", "status": "confirmed", "comment": "Pop!, Fusion!", "grouping": "",
         "warnings": ["energy: box had 5, yours (7) is newer - yours wins"]},
        {"id": "bad-00001", "status": "failed", "error": "MP3 write-back not proven"},
        {"id": "unk-00001", "status": "unknown_file", "error": "no such file"},
        {"id": "rej-00001", "status": "rejected", "error": "unknown keys ['x']"},
        {"id": "not-sent1", "status": "confirmed"}]})"))
                                      .object();
    boxsync::PushOutcome outcome;
    boxsync::collectPushResults(answer,
            {QStringLiteral("ok-000001"),
                    QStringLiteral("bad-00001"),
                    QStringLiteral("unk-00001"),
                    QStringLiteral("rej-00001"),
                    QStringLiteral("silent-01")},
            &outcome);
    EXPECT_EQ(QStringList({QStringLiteral("ok-000001")}), outcome.confirmed.keys());
    EXPECT_EQ(QStringLiteral("Pop!, Fusion!"),
            outcome.confirmed.value(QStringLiteral("ok-000001"))
                    .value(QStringLiteral("comment"))
                    .toString());
    EXPECT_EQ(4, outcome.problems.size()); // failed, unknown_file, rejected, no answer
    EXPECT_TRUE(outcome.problems.contains(QStringLiteral("silent-01")));
    EXPECT_EQ(QStringLiteral("MP3 write-back not proven"),
            outcome.problems.value(QStringLiteral("bad-00001")));
    EXPECT_FALSE(outcome.problems.contains(QStringLiteral("not-sent1")));
    EXPECT_FALSE(outcome.confirmed.contains(QStringLiteral("not-sent1")));
    EXPECT_EQ(1, outcome.warnings.size());

    // An unreadable answer confirms nothing.
    boxsync::PushOutcome none;
    boxsync::collectPushResults(QJsonObject(), {QStringLiteral("ok-000001")}, &none);
    EXPECT_TRUE(none.confirmed.isEmpty());
    EXPECT_EQ(1, none.problems.size());
}

} // namespace
