#include "library/externaldrive.h"

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QTemporaryDir>
#include <memory>

#include "control/controlobject.h"
#include "library/library_prefs.h"
#include "test/mixxxtest.h"

using namespace mixxx::externaldrive;
using mixxx::library::prefs::kExternalDriveFolderConfigKey;
using mixxx::library::prefs::kExternalDriveModeConfigKey;

// ANDY'S WISH (2026-12-09): an "External drive" mode like practice mode, on / off
// and remembered. On = Mixxx looks for the drive by a marker file, whatever
// letter Windows gave it. Not found = it asks for the folder and remembers it.
class ExternalDriveTest : public MixxxTest {
  protected:
    void SetUp() override {
        ASSERT_TRUE(m_dir.isValid());
        m_laptop = makeDir(QStringLiteral("laptop"));
        makeDir(QStringLiteral("laptop/Music"));
        m_volumes = {Volume{m_laptop, true}};
    }

    QString makeDir(const QString& relative) {
        EXPECT_TRUE(QDir(m_dir.path()).mkpath(relative));
        return m_dir.filePath(relative);
    }

    /// Plugs in a drive with a "Stems" folder under this letter.
    QString plugIn(const QString& letter) {
        makeDir(letter + QStringLiteral("/Stems"));
        const QString root = m_dir.filePath(letter);
        m_volumes.append(Volume{root, false});
        return root;
    }

    void unplugAll() {
        m_volumes = {Volume{m_laptop, true}};
    }

    void startMixxx() {
        m_pDrive.reset();
        m_pDrive = std::make_unique<ExternalDrive>(m_pConfig, [this] {
            return QStringList{m_laptop + QStringLiteral("/Music")};
        });
        ExternalDrive::Hooks hooks;
        hooks.volumes = [this] { return m_volumes; };
        hooks.pickFolder = [this](const QString&) {
            ++m_pickerShown;
            return m_picked;
        };
        hooks.askChooseOther = [this](const QString&) {
            ++m_questions;
            return m_chooseOther;
        };
        hooks.showError = [this](const QString& text) { m_errors.append(text); };
        hooks.musicDirs = [this] {
            return QStringList{m_laptop + QStringLiteral("/Music")};
        };
        m_pDrive->setHooks(hooks);
        QObject::connect(m_pDrive.get(),
                &ExternalDrive::message,
                m_pDrive.get(),
                [this](const QString& text, bool isProblem) {
                    (isProblem ? m_warnings : m_news).append(text);
                });
        m_pDrive->start();
        settle();
    }

    void settle() {
        QElapsedTimer timer;
        timer.start();
        while (m_pDrive->isSearching() && timer.elapsed() < 30000) {
            QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents, 50);
        }
        ASSERT_FALSE(m_pDrive->isSearching());
    }

    void flipSwitch(bool on) {
        ControlObject::set(kExternalDriveModeConfigKey, on ? 1.0 : 0.0);
        settle();
    }

    bool switchSaved() const {
        return m_pConfig->getValue(kExternalDriveModeConfigKey, false);
    }

    QTemporaryDir m_dir;
    QString m_laptop;
    QList<Volume> m_volumes;
    QString m_picked;
    bool m_chooseOther = false;
    int m_pickerShown = 0;
    int m_questions = 0;
    QStringList m_errors;
    QStringList m_warnings;
    QStringList m_news;
    std::unique_ptr<ExternalDrive> m_pDrive;
};

TEST_F(ExternalDriveTest, FirstSwitchOnAsksForTheFolderAndMarksTheDrive) {
    const QString root = plugIn(QStringLiteral("E"));
    m_picked = root + QStringLiteral("/Stems");
    startMixxx();
    EXPECT_FALSE(m_pDrive->isOn());
    EXPECT_EQ(0, m_pickerShown);

    flipSwitch(true);
    EXPECT_EQ(1, m_pickerShown);
    EXPECT_EQ(m_picked, m_pDrive->drive().musicPath);
    EXPECT_TRUE(switchSaved());
    EXPECT_EQ(1, m_news.size());
    const auto marker = readMarker(root);
    ASSERT_TRUE(marker);
    EXPECT_FALSE(marker->id.isEmpty());
    EXPECT_EQ(QStringLiteral("Stems"), marker->musicFolder);
}

TEST_F(ExternalDriveTest, FoundUnderAnotherLetterAfterARestartWithoutAsking) {
    const QString root = plugIn(QStringLiteral("E"));
    m_picked = root + QStringLiteral("/Stems");
    startMixxx();
    flipSwitch(true);
    const QString id = m_pDrive->drive().id;

    unplugAll();
    const QString newRoot = m_dir.filePath(QStringLiteral("G"));
    ASSERT_TRUE(QDir().rename(root, newRoot));
    m_volumes.append(Volume{newRoot, false});
    startMixxx();
    EXPECT_TRUE(m_pDrive->isOn());
    EXPECT_EQ(newRoot + QStringLiteral("/Stems"), m_pDrive->drive().musicPath);
    EXPECT_EQ(id, m_pDrive->drive().id);
    EXPECT_EQ(1, m_pickerShown); // only the very first time
    EXPECT_EQ(m_pDrive->drive().musicPath,
            m_pConfig->getValueString(kExternalDriveFolderConfigKey));
}

// A gig without the drive: a hint, but no window in the way.
TEST_F(ExternalDriveTest, StartWithoutTheDriveOnlySaysSo) {
    m_picked = plugIn(QStringLiteral("E")) + QStringLiteral("/Stems");
    startMixxx();
    flipSwitch(true);
    unplugAll();
    startMixxx();
    EXPECT_TRUE(m_pDrive->isOn());
    EXPECT_FALSE(m_pDrive->drive().isFound());
    EXPECT_EQ(1, m_warnings.size());
    EXPECT_EQ(0, m_questions);
    EXPECT_EQ(1, m_pickerShown);
}

TEST_F(ExternalDriveTest, SwitchOnWithoutTheKnownDriveAsksAndMayWait) {
    const QString root = plugIn(QStringLiteral("E"));
    m_picked = root + QStringLiteral("/Stems");
    startMixxx();
    flipSwitch(true);
    flipSwitch(false);
    EXPECT_FALSE(m_pDrive->drive().isFound());
    EXPECT_FALSE(switchSaved());

    unplugAll();
    flipSwitch(true); // "Not Now"
    EXPECT_EQ(1, m_questions);
    EXPECT_EQ(1, m_pickerShown);
    EXPECT_TRUE(m_pDrive->isOn());

    // plugged in later, off and on again
    m_volumes.append(Volume{root, false});
    flipSwitch(false);
    flipSwitch(true);
    EXPECT_TRUE(m_pDrive->drive().isFound());
    EXPECT_EQ(1, m_questions);
}

TEST_F(ExternalDriveTest, CancellingTheFirstPickerSwitchesOffAgain) {
    startMixxx();
    flipSwitch(true);
    EXPECT_EQ(1, m_pickerShown);
    EXPECT_FALSE(m_pDrive->isOn());
    EXPECT_FALSE(switchSaved());
    EXPECT_EQ(0.0, ControlObject::get(kExternalDriveModeConfigKey));
}

TEST_F(ExternalDriveTest, FoldersOnTheLaptopAreRefused) {
    startMixxx();
    for (const QString& folder : {QStringLiteral("laptop"),
                 QStringLiteral("laptop/Music"),
                 QStringLiteral("laptop/Music/House"),
                 QStringLiteral("laptop/Other")}) {
        m_picked = makeDir(folder);
        m_errors.clear();
        flipSwitch(true);
        EXPECT_EQ(1, m_errors.size()) << qPrintable(folder);
        EXPECT_FALSE(m_pDrive->isOn()) << qPrintable(folder);
    }
    EXPECT_FALSE(QFile::exists(m_laptop + QChar('/') + kMarkerFileName));
}

TEST_F(ExternalDriveTest, ChooseFolderInPreferencesReplacesTheFolderAndKeepsTheDrive) {
    const QString root = plugIn(QStringLiteral("E"));
    m_picked = root + QStringLiteral("/Stems");
    startMixxx();
    flipSwitch(true);
    const QString id = m_pDrive->drive().id;

    m_picked = m_laptop + QStringLiteral("/Music"); // a slip: the old folder stays
    m_pDrive->chooseFolder();
    settle();
    EXPECT_EQ(root + QStringLiteral("/Stems"), m_pDrive->drive().musicPath);

    m_picked = root; // the whole drive
    m_pDrive->chooseFolder();
    settle();
    EXPECT_EQ(root, m_pDrive->drive().musicPath);
    EXPECT_EQ(id, m_pDrive->drive().id);
    EXPECT_EQ(root, findDrive(m_volumes, id, QString()).musicPath);
}

TEST_F(ExternalDriveTest, SwitchedOffWhileSearchingStaysOff) {
    m_picked = plugIn(QStringLiteral("E")) + QStringLiteral("/Stems");
    startMixxx();
    flipSwitch(true);
    ControlObject::set(kExternalDriveModeConfigKey, 0.0);
    ControlObject::set(kExternalDriveModeConfigKey, 1.0);
    ControlObject::set(kExternalDriveModeConfigKey, 0.0);
    for (int i = 0; i < 20; ++i) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    }
    EXPECT_FALSE(m_pDrive->drive().isFound());
    EXPECT_FALSE(m_pDrive->isOn());
}

TEST_F(ExternalDriveTest, TheKnownDriveWinsOverAnotherMarkedOne) {
    const QString first = plugIn(QStringLiteral("E"));
    const QString second = plugIn(QStringLiteral("F"));
    ASSERT_TRUE(writeMarker(first, Marker{QStringLiteral("a"), QStringLiteral("Stems")}));
    ASSERT_TRUE(writeMarker(second, Marker{QStringLiteral("b"), QStringLiteral("Stems")}));
    EXPECT_EQ(QStringLiteral("b"), findDrive(m_volumes, QStringLiteral("b"), {}).id);
    EXPECT_EQ(QStringLiteral("a"), findDrive(m_volumes, QStringLiteral("a"), {}).id);
    EXPECT_EQ(QStringLiteral("a"), findDrive(m_volumes, {}, {}).id); // new laptop
}

TEST_F(ExternalDriveTest, BrokenMarkersAreIgnored) {
    const QString root = plugIn(QStringLiteral("E"));
    const auto write = [&root](const QByteArray& content) {
        QFile file(root + QChar('/') + kMarkerFileName);
        ASSERT_TRUE(file.open(QIODevice::WriteOnly));
        file.write(content);
    };
    for (const QByteArray& content : {QByteArray(),
                 QByteArray("not json"),
                 QByteArray(R"({"music_folder": "Stems"})"),
                 QByteArray(R"({"id": "a", "music_folder": "../laptop"})"),
                 QByteArray(R"({"id": "a", "music_folder": "Stems/../../laptop"})"),
                 QByteArray(R"({"id": "a", "music_folder": "/etc"})"),
                 QByteArray(R"({"id": "a", "music_folder": "C:/Windows"})"),
                 QByteArray(R"({"id": "a", "music_folder": "Gone"})")}) {
        write(content);
        EXPECT_FALSE(findDrive(m_volumes, QStringLiteral("a"), {}).isFound())
                << content.constData();
    }
}

// Without a marker only the folder itself is known. Once a drive has an id,
// whatever else sits under its old letter is not it.
TEST_F(ExternalDriveTest, TheOldFolderOnlyCountsForADriveWithoutMarker) {
    const QString folder = plugIn(QStringLiteral("E")) + QStringLiteral("/Stems");
    EXPECT_EQ(folder, findDrive(m_volumes, {}, folder).musicPath);
    EXPECT_FALSE(findDrive(m_volumes, QStringLiteral("a"), folder).isFound());
}

// CP235, Andy's note (2026-12-08): a quick way to plug it in and out.
// The track tables know the place of a file as Windows writes it, with backslashes. The
// drive icon was missing there because only the other spelling was compared.
TEST_F(ExternalDriveTest, FileOnTheDriveIsKnownInWindowsSpellingToo) {
    setMusicPathInUse(QStringLiteral("E:/Stems"));
    EXPECT_TRUE(isOnDriveInUse(QStringLiteral("E:/Stems/new/a.stem.m4a")));
    EXPECT_TRUE(isOnDriveInUse(QStringLiteral("E:\\Stems\\new\\a.stem.m4a")));
    EXPECT_FALSE(isOnDriveInUse(QStringLiteral("E:\\Stems 2\\a.stem.m4a")));
    EXPECT_FALSE(isOnDriveInUse(QStringLiteral("C:\\Stems\\new\\a.stem.m4a")));
    setMusicPathInUse(QString());
    EXPECT_FALSE(isOnDriveInUse(QStringLiteral("E:\\Stems\\new\\a.stem.m4a")));
}

TEST_F(ExternalDriveTest, PluggedInAndOutWhileMixxxRuns) {
    m_picked = plugIn(QStringLiteral("E")) + QStringLiteral("/Stems");
    startMixxx();
    flipSwitch(true);
    const auto volumes = m_volumes;
    const auto lookAgain = [this] {
        const auto pNumLooks = std::make_shared<int>(0);
        const auto connection = QObject::connect(m_pDrive.get(),
                &ExternalDrive::changed,
                m_pDrive.get(),
                [this, pNumLooks] { *pNumLooks += m_pDrive->isSearching() ? 0 : 1; });
        for (int i = 0; i < 4; ++i) {
            m_pDrive->volumesChanged(); // Windows repeats itself
        }
        QElapsedTimer timer;
        timer.start();
        while (*pNumLooks == 0 && timer.elapsed() < 30000) {
            QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents, 50);
        }
        QObject::disconnect(connection);
        EXPECT_EQ(1, *pNumLooks);
    };
    m_news.clear();
    m_warnings.clear();

    m_volumes.append(Volume{makeDir(QStringLiteral("F")), false}); // some USB stick
    lookAgain();
    EXPECT_TRUE(m_pDrive->drive().isFound());
    EXPECT_TRUE(m_news.isEmpty());

    unplugAll();
    lookAgain();
    EXPECT_FALSE(m_pDrive->drive().isFound());
    EXPECT_EQ(1, m_warnings.size());
    lookAgain(); // the stick again: he knows
    EXPECT_EQ(1, m_warnings.size());

    m_volumes = volumes;
    lookAgain();
    EXPECT_EQ(m_picked, m_pDrive->drive().musicPath);
    EXPECT_EQ(1, m_news.size());
    EXPECT_EQ(0, m_questions);
    EXPECT_EQ(1, m_pickerShown);
}
