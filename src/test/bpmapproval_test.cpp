#include "library/bpmapproval/bpmapproval.h"

#include <gtest/gtest.h>

#include <QSignalSpy>
#include <QSqlQuery>

#include "database/mixxxdb.h"
#include "library/boxsync/boxsync.h"
#include "test/mixxxdbtest.h"

using namespace mixxx::bpmapproval;

namespace {

class BpmApprovalTest : public MixxxDbTest {
  protected:
    BpmApprovalTest()
            : MixxxDbTest(true) {
        EXPECT_TRUE(MixxxDb::initDatabaseSchema(dbConnection()));
    }

    // Every official object's CREATE statement (tables, indexes, triggers, views).
    QStringList officialSchema() const {
        QSqlQuery query(dbConnection());
        EXPECT_TRUE(query.exec(QStringLiteral(
                "SELECT type || '|' || name || '|' || IFNULL(sql, '') FROM sqlite_master "
                "WHERE name NOT LIKE 'andy_%' ORDER BY type, name")));
        QStringList out;
        while (query.next()) {
            out << query.value(0).toString();
        }
        return out;
    }

    QString settingsSchemaVersion() const {
        QSqlQuery query(dbConnection());
        EXPECT_TRUE(query.exec(QStringLiteral(
                "SELECT value FROM settings WHERE name = 'mixxx.schema.version'")));
        return query.next() ? query.value(0).toString() : QString();
    }

    TrackId addLibraryRow(int id) {
        QSqlQuery query(dbConnection());
        EXPECT_TRUE(query.exec(QStringLiteral(
                "INSERT INTO library (id, artist, title, bpm) VALUES (%1, 'a', 't', 100)")
                                       .arg(id)));
        return TrackId(QVariant(id));
    }
};

TrackId tid(int id) {
    return TrackId(QVariant(id));
}

} // namespace

TEST_F(BpmApprovalTest, TableOnUpstreamDbLeavesOfficialTablesAlone) {
    const QStringList before = officialSchema();
    const QString version = settingsSchemaVersion();
    ASSERT_FALSE(before.isEmpty());
    ASSERT_FALSE(version.isEmpty());
    {
        Store store(dbConnection());
        EXPECT_EQ(&store, Store::instance());
        ASSERT_TRUE(store.setApproved({{addLibraryRow(7), 100.0}}, true));
    }
    EXPECT_EQ(nullptr, Store::instance());
    // twice: IF NOT EXISTS, rows kept
    EXPECT_TRUE(ensureTable(dbConnection()));
    EXPECT_EQ(1, loadAll(dbConnection()).size());
    EXPECT_EQ(before, officialSchema());
    EXPECT_EQ(version, settingsSchemaVersion());
    QSqlQuery query(dbConnection());
    ASSERT_TRUE(query.exec(QStringLiteral(
            "SELECT count(*) FROM sqlite_master WHERE name LIKE 'andy_%'")));
    ASSERT_TRUE(query.next());
    EXPECT_EQ(1, query.value(0).toInt()); // just andy_bpm_approved
}

TEST_F(BpmApprovalTest, ApproveRemoveAndMismatchGreys) {
    Store store(dbConnection());
    const TrackId id = addLibraryRow(1);
    EXPECT_EQ(State::NoBpm, store.state(id, 0));
    EXPECT_EQ(State::NotApproved, store.state(id, 97.53));

    QSignalSpy spy(&store, &Store::changed);
    ASSERT_TRUE(store.setApproved({{id, 97.53}}, true));
    EXPECT_EQ(1, spy.count());
    EXPECT_EQ(State::Approved, store.state(id, 97.53));
    EXPECT_EQ(State::Approved, store.state(id, 97.534)); // within 0.005
    // anything moved the BPM (re-analysis, official Mixxx, an edit) → grey again
    EXPECT_EQ(State::NotApproved, store.state(id, 97.6));
    EXPECT_EQ(State::NotApproved, store.state(id, 195.06));

    ASSERT_TRUE(store.setApproved({{id, 97.53}}, false));
    EXPECT_EQ(State::Removed, store.state(id, 97.53));
    EXPECT_FALSE(store.isApproved(id, 97.53));

    // survives a restart
    Store again(dbConnection());
    EXPECT_EQ(State::Removed, again.state(id, 97.53));
}

TEST_F(BpmApprovalTest, OrphanRowsRemovedAtStartup) {
    const TrackId kept = addLibraryRow(3);
    ASSERT_TRUE(ensureTable(dbConnection()));
    ASSERT_TRUE(storeRows(dbConnection(),
            {{kept, 120.0}, {tid(999), 90.0}},
            true,
            QDateTime::currentDateTime()));
    Store store(dbConnection());
    EXPECT_EQ(1, store.entries().size());
    EXPECT_TRUE(store.isApproved(kept, 120.0));
    EXPECT_EQ(State::NotApproved, store.state(tid(999), 90.0));
}

TEST(BpmApprovalRuleTest, BoxMatchRoundsMixxxToWholeNumber) {
    EXPECT_TRUE(matchesBoxBpm(71.5, 72));
    EXPECT_TRUE(matchesBoxBpm(97.33, 97));
    EXPECT_TRUE(matchesBoxBpm(82.08, 82));
    EXPECT_TRUE(matchesBoxBpm(128.0, 128));
    EXPECT_FALSE(matchesBoxBpm(82.6, 82));
    EXPECT_FALSE(matchesBoxBpm(0, 82));
    EXPECT_FALSE(matchesBoxBpm(82, 0));
    EXPECT_TRUE(matchesBoxBpm(97.53, 97.53)); // a box value with decimals
}

TEST(BpmApprovalRuleTest, AutoApproveKeepsMixxxValue) {
    const QList<TrackBpm> tracks{
            {tid(1), QStringLiteral("2026/Toxic Pony.mp3"), 71.5, QStringLiteral("A - Toxic Pony")},
            {tid(2), QStringLiteral("2026/Off.mp3"), 82.6, QStringLiteral("B - Off")},
            {tid(3), QStringLiteral("2026/Known.mp3"), 120.0, QStringLiteral("C - Known")},
            {tid(4), QStringLiteral("2026/Removed.mp3"), 90.02, QStringLiteral("D - Removed")},
            {tid(5), QStringLiteral("2026/NoBox.mp3"), 100.0, QStringLiteral("E - NoBox")},
            {tid(6), QString(), 100.0, QStringLiteral("F - Outside")},
            {tid(7), QStringLiteral("2026/NoBpm.mp3"), 0, QStringLiteral("G - NoBpm")},
            {tid(8), QStringLiteral("2026/CASE.mp3"), 99.6, QStringLiteral("H - Case")},
            {tid(9), QStringLiteral("2026/Moved.mp3"), 110.4, QStringLiteral("I - Moved")},
    };
    const QHash<QString, double> box{
            {QStringLiteral("2026/Toxic Pony.mp3"), 72},
            {QStringLiteral("2026/Off.mp3"), 82},
            {QStringLiteral("2026/Known.mp3"), 120},
            {QStringLiteral("2026/Removed.mp3"), 90},
            {QStringLiteral("2026/NoBpm.mp3"), 100},
            {QStringLiteral("2026/case.mp3"), 100},
            {QStringLiteral("2026/Moved.mp3"), 110},
    };
    const EntryMap current{
            {tid(3), Entry{120.0, true}},
            {tid(4), Entry{90.02, false}},
            {tid(9), Entry{108.0, false}}, // removed an OLD value; the BPM moved on
    };
    const AutoApproveResult result = autoApprove(tracks, box, current);
    EXPECT_EQ(3, result.approve.size());
    EXPECT_DOUBLE_EQ(71.5, result.approve.value(tid(1))); // Mixxx's value, not 72
    EXPECT_DOUBLE_EQ(99.6, result.approve.value(tid(8)));
    EXPECT_DOUBLE_EQ(110.4, result.approve.value(tid(9)));
    EXPECT_EQ(QStringList{QStringLiteral("B - Off: Mixxx 82.60, box 82")}, result.mismatches);
    EXPECT_EQ(1, result.alreadyApproved);
    EXPECT_EQ(1, result.keptRemoved);
}

TEST(BpmApprovalRuleTest, ApproveQueuesHighEntryWithMixxxValue) {
    const QDateTime now(QDate(2026, 12, 5), QTime(11, 30));
    const QJsonObject entry = boxsync::makeApprovedBpmEntry(
            QStringLiteral("C:/Music/Library/2026/x.mp3"),
            QStringLiteral("2026/x.mp3"),
            97.53,
            QStringLiteral("A"),
            QStringLiteral("T"),
            now);
    EXPECT_DOUBLE_EQ(97.53, entry.value(QStringLiteral("bpm")).toDouble());
    EXPECT_EQ(QStringLiteral("high"), entry.value(QStringLiteral("bpm_conf")).toString());
    EXPECT_FALSE(entry.contains(QStringLiteral("key")));
    EXPECT_FALSE(entry.value(QStringLiteral("id")).toString().isEmpty());
    // what goes over the wire: box keys only, the BPM as Andy's
    const QJsonObject wire = boxsync::wireEntry(entry, QStringLiteral("C:/Music/Library"));
    EXPECT_EQ(QStringLiteral("2026/x.mp3"), wire.value(QStringLiteral("relpath")).toString());
    EXPECT_EQ(QStringLiteral("high"), wire.value(QStringLiteral("bpm_conf")).toString());
    EXPECT_FALSE(wire.contains(QStringLiteral("location")));
}
