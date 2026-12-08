#include "library/stemretire.h"

#include <gtest/gtest.h>

using namespace mixxx::stemretire;
using mixxx::stemoriginal::HotcueBank;
using mixxx::stemoriginal::HotcueSlot;

namespace {

HotcueSlot cue(double at, const QString& label = QString()) {
    HotcueSlot slot;
    slot.used = true;
    slot.type = mixxx::CueType::HotCue;
    slot.startSeconds = at;
    slot.label = label;
    return slot;
}

RetirePlan plan() {
    RetirePlan p;
    p.label = QStringLiteral("Example Artist - Example Song");
    p.retireLocation = QStringLiteral("C:/m/OldStems/Example Artist - Example Song.stem.m4a");
    return p;
}

constexpr double kTol = 0.15;

} // namespace

// Same places, the old stem has the longer (newer) marker labels.
TEST(StemRetireTest, longerLabelOnTheOldStemIsCopied) {
    HotcueBank original, keep, retire;
    original[0] = cue(9.38, QStringLiteral("❶"));
    original[3] = cue(28.39, QStringLiteral("Ⓒ"));
    keep = original;
    retire[0] = cue(9.47, QStringLiteral("↓❶"));
    retire[3] = cue(28.48, QStringLiteral("↓Ⓒ"));
    RetirePlan p = plan();
    planCues(&p, original, keep, retire, 101, 101, kTol);
    EXPECT_TRUE(p.ready());
    EXPECT_EQ(QList<int>({0, 3}), p.toOriginal);
}

TEST(StemRetireTest, sameCuesNeedNothing) {
    HotcueBank original, keep, retire;
    original[1] = cue(12.94, QStringLiteral("❶"));
    retire[1] = cue(13.03, QStringLiteral("❶"));
    RetirePlan p = plan();
    planCues(&p, original, keep, retire, 101, 101, kTol);
    EXPECT_TRUE(p.ready());
    EXPECT_TRUE(p.toOriginal.isEmpty());
}

// An empty / shorter old label never overwrites the original's.
TEST(StemRetireTest, shorterOldLabelIsIgnored) {
    HotcueBank original, keep, retire;
    original[0] = cue(5.0, QStringLiteral("sync"));
    retire[0] = cue(5.04);
    original[2] = cue(20.0, QStringLiteral("↓❶"));
    retire[2] = cue(20.04, QStringLiteral("❶"));
    RetirePlan p = plan();
    planCues(&p, original, keep, retire, 101, 101, kTol);
    EXPECT_TRUE(p.ready());
    EXPECT_TRUE(p.toOriginal.isEmpty());
}

// A cue that only moved slot (N3 moved auto markers 5-8 -> 9+) is already there.
TEST(StemRetireTest, sameCueInAnotherSlotIsAlreadyThere) {
    HotcueBank original, keep, retire;
    original[9] = cue(60.0, QStringLiteral("⏱"));
    retire[5] = cue(60.05, QStringLiteral("⏱"));
    RetirePlan p = plan();
    planCues(&p, original, keep, retire, 101, 101, kTol);
    EXPECT_TRUE(p.ready());
    EXPECT_TRUE(p.toOriginal.isEmpty());
}

TEST(StemRetireTest, cueInAnEmptySlotGoesToTheOriginal) {
    HotcueBank original, keep, retire;
    original[0] = cue(1.0);
    keep[0] = cue(1.0);
    retire[0] = cue(1.04);
    retire[2] = cue(56.38);
    RetirePlan p = plan();
    planCues(&p, original, keep, retire, 101, 101, kTol);
    EXPECT_TRUE(p.ready());
    EXPECT_EQ(QList<int>({2}), p.toOriginal);
}

TEST(StemRetireTest, slotUsedDifferentlyIsAConflict) {
    HotcueBank original, keep, retire;
    original[2] = cue(40.0);
    retire[2] = cue(51.62);
    RetirePlan p = plan();
    planCues(&p, original, keep, retire, 101, 101, kTol);
    EXPECT_FALSE(p.ready());
    EXPECT_TRUE(p.line.startsWith(QStringLiteral("SKIPPED")));
}

TEST(StemRetireTest, keptStemSlotUsedDifferentlyIsAConflict) {
    HotcueBank original, keep, retire;
    keep[4] = cue(30.0);
    retire[4] = cue(83.52);
    RetirePlan p = plan();
    planCues(&p, original, keep, retire, 101, 101, kTol);
    EXPECT_FALSE(p.ready());
}

TEST(StemRetireTest, differentBpmIsAConflict) {
    HotcueBank original, keep, retire;
    RetirePlan p = plan();
    planCues(&p, original, keep, retire, 74, 148, kTol);
    EXPECT_FALSE(p.ready());
}

TEST(StemRetireTest, aHundredthOfABpmIsTheSameBpm) {
    HotcueBank original, keep, retire;
    RetirePlan p = plan();
    planCues(&p, original, keep, retire, 77.83, 77.84, kTol);
    EXPECT_TRUE(p.ready());
}

TEST(StemRetireTest, archiveSitsNextToTheLibraryFolder) {
    const QStringList dirs{QStringLiteral("C:/Users/you/Music/Library"),
            QStringLiteral("C:/Users/you/Music/OldStems/")};
    EXPECT_EQ(QStringLiteral("C:/Users/you/Music/retiredStems/OldStems/sub/A - B.stem.m4a"),
            archivePathFor(QStringLiteral("C:/Users/you/Music/OldStems/sub/A - B.stem.m4a"),
                    dirs));
}

TEST(StemRetireTest, noArchiveInsideALibraryFolder) {
    // The library folder's parent is itself a library folder: the archive would
    // be scanned again, so nothing is moved.
    const QStringList dirs{QStringLiteral("C:/music"), QStringLiteral("C:/music/OldStems")};
    QString error;
    EXPECT_TRUE(archivePathFor(QStringLiteral("C:/music/OldStems/A.stem.m4a"), dirs, &error)
                    .isEmpty());
    EXPECT_FALSE(error.isEmpty());
    EXPECT_TRUE(archivePathFor(QStringLiteral("D:/elsewhere/A.stem.m4a"), dirs).isEmpty());
}
