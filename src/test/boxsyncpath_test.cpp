#include <gtest/gtest.h>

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

} // namespace
