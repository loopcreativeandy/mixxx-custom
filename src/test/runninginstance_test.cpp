#include "util/runninginstance.h"

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QFile>
#include <QProcess>
#include <QTemporaryDir>

using mixxx::RunningInstance;

// ANDY'S WISH (2026-12-30): warn when a Mixxx is already running, also one that hangs
// without a window. After a crash Mixxx must start as always.
class RunningInstanceTest : public testing::Test {
  protected:
    void SetUp() override {
        ASSERT_TRUE(m_dir.isValid());
    }
    QTemporaryDir m_dir;
};

TEST_F(RunningInstanceTest, SecondOneIsNoticed) {
    RunningInstance first(m_dir.path());
    EXPECT_TRUE(first.claim());
    EXPECT_TRUE(first.claim());

    RunningInstance second(m_dir.path());
    EXPECT_FALSE(second.claim());
    EXPECT_EQ(QCoreApplication::applicationPid(), second.otherProcessId());
}

TEST_F(RunningInstanceTest, CheckAgainWorksWhenTheFirstOneIsGone) {
    auto pFirst = std::make_unique<RunningInstance>(m_dir.path());
    ASSERT_TRUE(pFirst->claim());
    RunningInstance second(m_dir.path());
    ASSERT_FALSE(second.claim());
    pFirst.reset();
    EXPECT_TRUE(second.claim());
}

TEST_F(RunningInstanceTest, OtherSettingsFolderIsNoProblem) {
    QTemporaryDir otherDir;
    RunningInstance first(m_dir.path());
    RunningInstance second(otherDir.path());
    EXPECT_TRUE(first.claim());
    EXPECT_TRUE(second.claim());
}

#ifdef __LINUX__
TEST_F(RunningInstanceTest, LeftoverOfACrashDoesNotBlockTheStart) {
    // The number of a process that is gone
    QProcess process;
    process.start(QStringLiteral("true"), QStringList());
    ASSERT_TRUE(process.waitForStarted());
    const qint64 deadPid = process.processId();
    ASSERT_TRUE(process.waitForFinished());

    QFile file(m_dir.filePath(QStringLiteral("andy_running.lock")));
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    file.write(QByteArray::number(deadPid) + "\nmixxx\n" +
            QSysInfo::machineHostName().toUtf8() + '\n');
    file.close();

    RunningInstance instance(m_dir.path());
    EXPECT_TRUE(instance.claim());
}
#endif

TEST_F(RunningInstanceTest, FirstStartWithoutASettingsFolder) {
    RunningInstance instance(m_dir.filePath(QStringLiteral("new/folder")));
    EXPECT_TRUE(instance.claim());
    EXPECT_TRUE(QFile::exists(m_dir.filePath(QStringLiteral("new/folder/andy_running.lock"))));
}
