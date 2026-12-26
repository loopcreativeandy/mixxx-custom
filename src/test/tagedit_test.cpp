#include "library/trackedits/tagedit.h"

#include <gtest/gtest.h>

#include <QAbstractItemView>
#include <QCompleter>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLineEdit>
#include <QTemporaryDir>
#include <QTest>

#include "library/boxsync/boxsync.h"
#include "controllers/keyboard/keyboardeventfilter.h"
#include "library/trackedits/dlgtagtracks.h"
#include "test/mixxxtest.h"

using namespace mixxx::trackedits;

namespace {

const QString kLobster = QStringLiteral("\U0001F99E");

// Invented tags in the shape of his comments: tier, hand tags, AndyS, machine block.
QString sampleComment() {
    return QStringLiteral("AAAAA, Zouk!, Chill!, AAA261001, AndySTTT, ") + kLobster +
            QStringLiteral("dance72, ") + kLobster + QStringLiteral("prog:I-V-vi-IV, ") +
            QStringLiteral("fix8A mix8Acompat mix9Acompat");
}

} // namespace

TEST(TagEditTest, machineFieldsAreRecognised) {
    EXPECT_TRUE(isMachineField(kLobster + QStringLiteral("dance72")));
    EXPECT_TRUE(isMachineField(QStringLiteral("fix8A mix8Acompat mix9Acompat")));
    EXPECT_TRUE(isMachineField(QStringLiteral("clawyenergy55")));
    EXPECT_FALSE(isMachineField(QStringLiteral("Zouk!")));
    // stays up front where he sees it (TAG_SCHEMA 3n)
    EXPECT_FALSE(isMachineField(kLobster + QStringLiteral("AIdetected")));
    // one human piece makes the whole field his
    EXPECT_FALSE(isMachineField(QStringLiteral("fix8A slow")));
}

TEST(TagEditTest, handTagsHideMachineBlockAndAndyS) {
    EXPECT_EQ(QStringList({"AAAAA", "Zouk!", "Chill!", "AAA261001"}), handTags(sampleComment()));
}

TEST(TagEditTest, handTagCountsAreAUnionWithCounts) {
    const auto counts = handTagCounts({QStringLiteral("Zouk!, Chill!"),
            QStringLiteral("Chill!, Pop!"),
            QStringLiteral("Chill!")});
    ASSERT_EQ(3, counts.size());
    EXPECT_EQ("Zouk!", counts[0].first);
    EXPECT_EQ(1, counts[0].second);
    EXPECT_EQ("Chill!", counts[1].first);
    EXPECT_EQ(3, counts[1].second);
    EXPECT_EQ("Pop!", counts[2].first);
}

TEST(TagEditTest, minusEntriesAreRemovals) {
    QStringList add;
    QStringList remove;
    parseTagText(QStringLiteral(" Pop, -Sad!, , -, chill ,Pop, - Dark! "), &add, &remove);
    EXPECT_EQ(QStringList({"Pop", "chill"}), add);
    EXPECT_EQ(QStringList({"Sad!", "Dark!"}), remove);
}

TEST(TagEditTest, typedTagsTakeTheListSpelling) {
    const QStringList list = {"Zoukable!", "Pop!", "Fusion!", "LastSong!"};
    EXPECT_EQ("Pop!", canonicalTag(QStringLiteral("pop"), list));
    EXPECT_EQ("Pop!", canonicalTag(QStringLiteral("POP!"), list));
    EXPECT_EQ("Brandnew", canonicalTag(QStringLiteral(" Brandnew "), list));
    EXPECT_TRUE(isKnownTag(QStringLiteral("fusion"), list));
    EXPECT_FALSE(isKnownTag(QStringLiteral("fusoin"), list));
}

TEST(TagEditTest, didYouMeanFindsCloseTypos) {
    const QStringList list = {"Zoukable!", "Pop!", "Fusion!", "LastSong!"};
    EXPECT_EQ("Fusion!", didYouMean(QStringLiteral("Fusoin!"), list));
    EXPECT_EQ("Pop!", didYouMean(QStringLiteral("pip"), list));
    EXPECT_EQ("LastSong!", didYouMean(QStringLiteral("lastsogn"), list));
    EXPECT_TRUE(didYouMean(QStringLiteral("fusion"), list).isEmpty()); // known
    EXPECT_TRUE(didYouMean(QStringLiteral("Glockenspiel"), list).isEmpty());
}

TEST(TagEditTest, addsGoBeforeTheMachineBlockAndRemovesIgnoreCase) {
    TagEdit edit;
    edit.add = {QStringLiteral("Pop!"), QStringLiteral("zouk!")}; // zouk! already there
    edit.remove = {QStringLiteral("chill!"), kLobster + QStringLiteral("dance72")};
    const QString result = applyToComment(sampleComment(), edit, QString());
    EXPECT_EQ(QStringLiteral("AAAAA, Zouk!, AAA261001, Pop!, AndySTTT, ") + kLobster +
                    QStringLiteral("dance72, ") + kLobster +
                    QStringLiteral("prog:I-V-vi-IV, fix8A mix8Acompat mix9Acompat"),
            result);
}

TEST(TagEditTest, datedRatingReplacesOnlyTheSameDay) {
    TagEdit edit;
    edit.rate = QStringLiteral("S");
    EXPECT_EQ("Zouk!, AAA261001, SSS261203",
            applyToComment(QStringLiteral("Zouk!, AAA261001"), edit, QStringLiteral("261203")));
    EXPECT_EQ("Zouk!, AAA261001, SSS261203",
            applyToComment(QStringLiteral("Zouk!, AAA261001, BBB261203"),
                    edit,
                    QStringLiteral("261203")));
}

TEST(TagEditTest, mainTierReplacesTheOldOneAndItsAndySToken) {
    TagEdit edit;
    edit.add = {QStringLiteral("SSSSS")};
    const QString result = applyToComment(sampleComment(), edit, QString());
    EXPECT_TRUE(result.startsWith(QStringLiteral("SSSSS, Zouk!, Chill!, AAA261001, AndySTTTT, ")))
            << result.toStdString();
    EXPECT_FALSE(result.contains(QStringLiteral("AAAAA")));
}

TEST(TagEditTest, energyCodeGoesFirstInGrouping) {
    const QString inferred = QStringLiteral("520") + kLobster + QStringLiteral("energy");
    EXPECT_EQ("77777 high energy",
            applyToGrouping(QStringLiteral("33333 low energy ") + inferred, QStringLiteral("7")));
    EXPECT_EQ("00000 ambient", applyToGrouping(QString(), QStringLiteral("0")));
    EXPECT_EQ("99999 party Wedding",
            applyToGrouping(QStringLiteral("55555 midlevel energy, Wedding"), QStringLiteral("9")));
    EXPECT_EQ("Wedding", applyToGrouping(QStringLiteral("Wedding"), QString())); // unset
}

TEST(TagEditTest, outboxEntryHasTheWireFormat) {
    TagEdit edit;
    edit.add = {QStringLiteral("Pop!")};
    edit.remove = {QStringLiteral("Sad!")};
    edit.rate = QStringLiteral("A");
    edit.energy = QStringLiteral("7");
    const QDateTime time(QDate(2026, 12, 3), QTime(9, 15, 0));
    const QJsonObject entry = makeOutboxEntry(edit,
            QStringLiteral("C:/Music/Library/2026/a.mp3"),
            QStringLiteral("2026/a.mp3"),
            QStringLiteral("Artist"),
            QStringLiteral("Title"),
            QStringLiteral("Zouk!, Sad!"),
            QStringLiteral("33333 low energy"),
            time);
    EXPECT_EQ(36, entry["id"].toString().size()); // uuid
    EXPECT_EQ("2026/a.mp3", entry["relpath"].toString());
    EXPECT_EQ("2026-12-03T09:15:00", entry["time"].toString());
    EXPECT_EQ(QJsonArray({"Pop!"}), entry["add"].toArray());
    EXPECT_EQ(QJsonArray({"Sad!"}), entry["remove"].toArray());
    EXPECT_EQ("A", entry["rates"].toObject().value(QStringLiteral("261203")).toString());
    EXPECT_EQ("7", entry["energy"].toString());
    EXPECT_EQ("33333 low energy", entry["base_grouping"].toString());
    EXPECT_NE(entry["id"], makeOutboxEntry(edit, {}, {}, {}, {}, {}, {}, time).value(QStringLiteral("id")));
}

TEST(TagEditTest, confirmedEntriesMoveToTheArchiveOthersStay) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QDateTime time(QDate(2026, 12, 3), QTime(9, 15, 0));
    TagEdit edit;
    edit.add = {QStringLiteral("Pop!")};
    const QJsonObject a = makeOutboxEntry(edit, "/m/a.mp3", "a.mp3", {}, {}, {}, {}, time);
    const QJsonObject b = makeOutboxEntry(edit, "/m/b.mp3", "b.mp3", {}, {}, {}, {}, time);
    const QJsonObject c = makeOutboxEntry(edit, "/m/a.mp3", "a.mp3", {}, {}, {}, {}, time);
    ASSERT_TRUE(appendToOutbox(dir.path(), {a, b}));
    {
        // a broken line (e.g. a half-written one) is never dropped
        QFile file(outboxFilePath(dir.path()));
        ASSERT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Append));
        file.write("{not json\n");
    }
    ASSERT_TRUE(appendToOutbox(dir.path(), {c}));
    QStringList bad;
    EXPECT_EQ(3, readOutbox(dir.path(), &bad).size());
    EXPECT_EQ(1, bad.size());
    EXPECT_EQ(QSet<QString>({"/m/a.mp3", "/m/b.mp3"}), unsyncedLocations(dir.path()));

    QJsonObject result;
    result["status"] = QStringLiteral("confirmed");
    QHash<QString, QJsonObject> confirmed;
    confirmed.insert(a["id"].toString(), result);
    confirmed.insert(c["id"].toString(), result);
    confirmed.insert(QStringLiteral("unknown-id"), result);
    EXPECT_EQ(2, archiveConfirmed(dir.path(), confirmed, time));

    const QList<QJsonObject> left = readOutbox(dir.path(), &bad);
    ASSERT_EQ(1, left.size());
    EXPECT_EQ(b["id"], left[0]["id"]);
    EXPECT_EQ(2, bad.size()); // the broken line is still there (read twice into `bad`)
    EXPECT_EQ(QSet<QString>({"/m/b.mp3"}), unsyncedLocations(dir.path()));

    QFile archive(archiveFilePath(dir.path(), time.date()));
    EXPECT_TRUE(archive.fileName().endsWith(QStringLiteral("track_edits/sent/2026-12.jsonl")));
    ASSERT_TRUE(archive.open(QIODevice::ReadOnly));
    const QList<QByteArray> lines = archive.readAll().trimmed().split('\n');
    ASSERT_EQ(2, lines.size());
    const QJsonObject archived = QJsonDocument::fromJson(lines[0]).object();
    EXPECT_EQ(a["id"], archived["id"]);
    EXPECT_EQ("confirmed", archived["result"].toObject().value(QStringLiteral("status")).toString());
    EXPECT_EQ(0, archiveConfirmed(dir.path(), confirmed, time)); // nothing left to move
}

TEST(TagEditTest, relpathOnlyInsideTheLibraryRoot) {
    const QString root = QStringLiteral("/home/you/Music/Library");
    EXPECT_EQ("2026/a b.mp3", boxsync::relpathOf(root, QStringLiteral("/home/you/Music/Library/2026/a b.mp3")));
    EXPECT_EQ("x.mp3", boxsync::relpathOf(root + QChar('/'), root + QStringLiteral("/x.mp3")));
    EXPECT_TRUE(boxsync::relpathOf(root, QStringLiteral("/home/you/Music/LibraryOld/x.mp3")).isEmpty());
    EXPECT_TRUE(boxsync::relpathOf(root, QStringLiteral("/home/you/Music/Library/x.txt")).isEmpty());
    EXPECT_TRUE(boxsync::relpathOf(QString(), root + QStringLiteral("/x.mp3")).isEmpty());
    QJsonObject config;
    // (backslashes only turn into '/' on Windows: fromNativeSeparators)
    config["library_root"] = QStringLiteral(" C:/Users/you/Music/Library// ");
    EXPECT_EQ("C:/Users/you/Music/Library", boxsync::libraryRootOf(config));
}

// The tag box through real widgets.
class DlgTagTracksTest : public MixxxTest {};

TEST_F(DlgTagTracksTest, minusCompletesFromTheSongsOwnTags) {
    DlgTagTracks dialog(nullptr,
            QStringLiteral("Artist - Title"),
            {sampleComment()},
            {"Zoukable!", "Pop!", "Fusion!", "Sensual!"});
    dialog.show();
    ASSERT_TRUE(QTest::qWaitForWindowExposed(&dialog));
    QLineEdit* pField = dialog.tagField();
    pField->setFocus();

    // list completion, Right takes it and adds ", "
    QTest::keyClicks(pField, "se");
    QCompleter* pCompleter = pField->findChild<QCompleter*>();
    ASSERT_NE(nullptr, pCompleter);
    ASSERT_TRUE(pCompleter->popup()->isVisible());
    QTest::keyClick(pCompleter->popup(), Qt::Key_Right);
    EXPECT_EQ("Sensual!, ", pField->text());

    // after "-": only the song's own tags (machine block not among them)
    QTest::keyClicks(pField, "-ch");
    ASSERT_TRUE(pCompleter->popup()->isVisible());
    EXPECT_EQ(1, pCompleter->completionCount());
    QTest::keyClick(pCompleter->popup(), Qt::Key_Return);
    EXPECT_EQ("Sensual!, -Chill!, ", pField->text());
    EXPECT_TRUE(dialog.isVisible()); // Enter on the popup did not save

    QTest::keyClicks(pField, "pop, Fusoin");
    EXPECT_TRUE(dialog.warningText().contains(QStringLiteral("did you mean")));
    EXPECT_TRUE(dialog.warningText().contains(QStringLiteral("Fusion!")));

    dialog.setRate(QStringLiteral("A"));
    dialog.setEnergy(QStringLiteral("7"));
    const TagEdit edit = dialog.edit();
    // unknown tags are accepted as typed; known ones take the list spelling
    EXPECT_EQ(QStringList({"Sensual!", "Pop!", "Fusoin"}), edit.add);
    EXPECT_EQ(QStringList({"Chill!"}), edit.remove);
    EXPECT_EQ("A", edit.rate);
    EXPECT_EQ("7", edit.energy);
}

// CP207, Andy: "can Alt and AltGr always do the same thing? It's a bit weird to me
// if they don't." AltGr arrives as Ctrl+Alt on Windows.
TEST_F(DlgTagTracksTest, altGrSetsEnergyAndRatingLikeAlt) {
    DlgTagTracks dialog(nullptr, QStringLiteral("Artist - Title"), {sampleComment()}, {"Pop!"});
    dialog.show();
    ASSERT_TRUE(QTest::qWaitForWindowExposed(&dialog));
    QLineEdit* pField = dialog.tagField();
    pField->setFocus();
    const auto altGr = Qt::ControlModifier | Qt::AltModifier;

    QTest::keyClick(pField, Qt::Key_7, altGr);
    EXPECT_EQ("7", dialog.energy());
    QTest::keyClick(pField, Qt::Key_B, altGr);
    EXPECT_EQ("B", dialog.rate());
    QTest::keyClick(pField, Qt::Key_B, Qt::AltModifier); // same key again = unchanged
    EXPECT_EQ("", dialog.rate());
    QTest::keyClick(pField, Qt::Key_3, Qt::AltModifier);
    EXPECT_EQ("3", dialog.energy());
    EXPECT_EQ("", pField->text()); // nothing typed into the field
}

TEST(KeyboardAltGrTest, altGrKeyActsAsAltInKeyboardMappings) {
    QKeyEvent winAltGr(QEvent::KeyPress, Qt::Key_Left, Qt::ControlModifier | Qt::AltModifier);
    EXPECT_EQ(QKeySequence(QStringLiteral("Ctrl+Alt+Left")),
            KeyboardEventFilter::getKeySeq(&winAltGr));
    EXPECT_EQ(QKeySequence(QStringLiteral("Alt+Left")),
            KeyboardEventFilter::getKeySeq(&winAltGr, true));
    QKeyEvent linuxAltGr(QEvent::KeyPress, Qt::Key_Left, Qt::GroupSwitchModifier);
    EXPECT_EQ(QKeySequence(QStringLiteral("Alt+Left")),
            KeyboardEventFilter::getKeySeq(&linuxAltGr, true));
    QKeyEvent ctrl(QEvent::KeyPress, Qt::Key_Left, Qt::ControlModifier);
    EXPECT_EQ(QKeySequence(QStringLiteral("Ctrl+Left")), KeyboardEventFilter::getKeySeq(&ctrl, true));
}
