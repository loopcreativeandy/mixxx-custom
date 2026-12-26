#include "recording/recordingmanager.h"

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QTemporaryDir>
#include <QThread>
#include <functional>
#include <memory>
#include <vector>

#include "control/controlobject.h"
#include "effects/effectsmanager.h"
#include "engine/channelhandle.h"
#include "engine/enginemixer.h"
#include "engine/sidechain/enginesidechain.h"
#include "library/settracklist.h"
#include "mixer/playerinfo.h"
#include "recording/defs_recording.h"
#include "test/mixxxtest.h"
#include "track/track.h"

// CP218 (audit): Andy's set recordings keep their name and tracklist however
// the recording ends, and songs played during it are saved like any other.
// Uses the real engine recorder (WAV, no sound card).
class RecordingManagerTest : public MixxxTest {
  protected:
    void SetUp() override {
        ASSERT_TRUE(m_dir.isValid());
        config()->setValue(ConfigKey(RECORDING_PREF_KEY, "Directory"), m_dir.path());
        config()->setValue(ConfigKey(RECORDING_PREF_KEY, "Encoding"), QString(ENCODING_WAVE));
        for (const char* item : {"num_decks", "num_samplers", "num_preview_decks"}) {
            m_controls.push_back(std::make_unique<ControlObject>(
                    ConfigKey(QStringLiteral("[App]"), QString::fromLatin1(item))));
        }
        m_controls.push_back(std::make_unique<ControlObject>(
                ConfigKey(QStringLiteral("[Controls]"), QStringLiteral("zouk_mode"))));
        auto pChannelHandleFactory = std::make_shared<ChannelHandleFactory>();
        m_pEffectsManager = std::make_unique<EffectsManager>(config(), pChannelHandleFactory);
        m_pEngine = std::make_unique<EngineMixer>(config(),
                QStringLiteral("[Master]"),
                m_pEffectsManager.get(),
                pChannelHandleFactory,
                true);
        ControlObject::set(ConfigKey(QStringLiteral("[App]"), QStringLiteral("samplerate")),
                44100);
        PlayerInfo::create(); // needs the crossfader of the engine
        m_pManager = std::make_unique<RecordingManager>(config(), m_pEngine.get());
    }

    void TearDown() override {
        m_pEngine.reset();
        m_pManager.reset();
        m_pEffectsManager.reset();
        PlayerInfo::destroy();
        m_controls.clear();
    }

    /// Feeds silence to the recorder until `done` (waits for the event, the
    /// limit only ends a hanging test).
    bool feedUntil(const std::function<bool()>& done) {
        const std::vector<CSAMPLE> silence(2 * 8192, 0.0f);
        QElapsedTimer timer;
        timer.start();
        while (!done()) {
            if (timer.elapsed() > 30000) {
                return false;
            }
            m_pEngine->getSideChain()->writeSamples(silence.data(), 8192);
            QThread::msleep(1);
            QCoreApplication::processEvents();
        }
        return true;
    }

    bool startAndPlay(const QString& title) {
        m_pManager->startRecording();
        if (!feedUntil([this] { return m_pManager->isRecordingActive(); })) {
            return false;
        }
        m_pTrack = Track::newDummy(m_dir.filePath(title + QStringLiteral(".mp3")),
                TrackId(QVariant(11)));
        m_pTrack->setArtist(QStringLiteral("Some Artist"));
        m_pTrack->setTitle(title);
        accrue(m_pTrack, 31000);
        return true;
    }

    void accrue(const TrackPointer& pTrack, qint64 millis) {
        m_pManager->accrueTrack(pTrack, millis);
    }

    /// The one finished recording: named after its song, with its tracklist.
    void expectNamedWithTracklist(const QString& title) {
        const QStringList wavs = QDir(m_dir.path()).entryList({QStringLiteral("*.wav")});
        ASSERT_EQ(1, wavs.size());
        EXPECT_TRUE(wavs.first().endsWith(QStringLiteral("_X__") + title + QStringLiteral(".wav")))
                << wavs.first().toStdString();
        const auto entries = mixxx::settracklist::read(m_dir.filePath(wavs.first()));
        ASSERT_EQ(1, entries.size());
        EXPECT_QSTRING_EQ(title, entries.first().title);
        EXPECT_QSTRING_EQ(QStringLiteral("Some Artist"), entries.first().artist);
        EXPECT_GE(entries.first().playedMillis, 31000);
    }

    QTemporaryDir m_dir;
    std::vector<std::unique_ptr<ControlObject>> m_controls;
    std::unique_ptr<EffectsManager> m_pEffectsManager;
    std::unique_ptr<EngineMixer> m_pEngine;
    std::unique_ptr<RecordingManager> m_pManager;
    TrackPointer m_pTrack;
};

TEST_F(RecordingManagerTest, StoppedRecordingGetsNameAndTracklist) {
    ASSERT_TRUE(startAndPlay(QStringLiteral("Paperweight")));
    m_pManager->stopRecording();
    ASSERT_TRUE(feedUntil([this] { return !m_pManager->isRecordingActive(); }));
    expectNamedWithTracklist(QStringLiteral("Paperweight"));
}

// The file is closed up to a second after the press, meanwhile the button still
// shows "recording".
TEST_F(RecordingManagerTest, StopPressedTwiceKeepsNameAndTracklist) {
    ASSERT_TRUE(startAndPlay(QStringLiteral("Paperweight")));
    m_pManager->slotToggleRecording(1.0);
    m_pManager->slotToggleRecording(1.0);
    ASSERT_TRUE(feedUntil([this] { return !m_pManager->isRecordingActive(); }));
    expectNamedWithTracklist(QStringLiteral("Paperweight"));
}

// Same order as when Mixxx closes: the engine goes first, its last signals
// never arrive.
TEST_F(RecordingManagerTest, ClosingMixxxWhileRecordingKeepsNameAndTracklist) {
    ASSERT_TRUE(startAndPlay(QStringLiteral("Paperweight")));
    m_pManager->prepareForQuit();
    m_pEngine.reset();
    m_pManager->finishForQuit();
    expectNamedWithTracklist(QStringLiteral("Paperweight"));
}

TEST_F(RecordingManagerTest, ClosingMixxxRightAfterStopKeepsNameAndTracklist) {
    ASSERT_TRUE(startAndPlay(QStringLiteral("Paperweight")));
    m_pManager->stopRecording();
    m_pManager->prepareForQuit();
    m_pEngine.reset();
    m_pManager->finishForQuit();
    expectNamedWithTracklist(QStringLiteral("Paperweight"));
}

// Mixxx writes a song's edits (hotcues, play count, BPM) to the library when
// nothing uses it any more. The recording must not hold on to it, or a crash
// at the end of a set loses the edits of every song of that set.
TEST_F(RecordingManagerTest, PlayedSongsAreReleasedWhileRecording) {
    ASSERT_TRUE(startAndPlay(QStringLiteral("Paperweight")));
    const std::weak_ptr<Track> pWeak = m_pTrack;
    m_pTrack.reset();
    EXPECT_TRUE(pWeak.expired());
    m_pManager->stopRecording();
    ASSERT_TRUE(feedUntil([this] { return !m_pManager->isRecordingActive(); }));
    expectNamedWithTracklist(QStringLiteral("Paperweight"));
}

// A title corrected during the set ends up in the tracklist.
TEST_F(RecordingManagerTest, TitleEditedWhilePlayingIsUsed) {
    ASSERT_TRUE(startAndPlay(QStringLiteral("Paperwait")));
    m_pTrack->setTitle(QStringLiteral("Paperweight"));
    accrue(m_pTrack, 1000);
    m_pManager->stopRecording();
    ASSERT_TRUE(feedUntil([this] { return !m_pManager->isRecordingActive(); }));
    expectNamedWithTracklist(QStringLiteral("Paperweight"));
}

// CP223: a crash while recording
// leaves the audio file - now also the tracklist of the songs so far.
TEST_F(RecordingManagerTest, TracklistIsOnDiskWhileRecording) {
    const auto sidecars = [this] {
        return QDir(m_dir.path()).entryList({QStringLiteral("*.tracks.json")});
    };
    ASSERT_TRUE(startAndPlay(QStringLiteral("FirstSong")));
    ASSERT_TRUE(feedUntil([&] { return !sidecars().isEmpty(); }));
    ASSERT_TRUE(m_pManager->isRecordingActive());
    // under the name the audio file has right now, songs found by read()
    const QString location = m_pManager->getRecordingLocation();
    auto entries = mixxx::settracklist::read(location);
    ASSERT_EQ(1, entries.size());
    EXPECT_QSTRING_EQ(QStringLiteral("FirstSong"), entries.first().title);

    // the next song joins the list as soon as it has its 30 s
    const TrackPointer pSecond = Track::newDummy(
            m_dir.filePath(QStringLiteral("SecondSong.mp3")), TrackId(QVariant(12)));
    pSecond->setTitle(QStringLiteral("SecondSong"));
    accrue(pSecond, 20000);
    accrue(pSecond, 11000);
    EXPECT_TRUE(feedUntil([&] { return mixxx::settracklist::read(location).size() == 2; }));

    // normal stop: one tracklist, under the final name
    m_pManager->stopRecording();
    ASSERT_TRUE(feedUntil([this] { return !m_pManager->isRecordingActive(); }));
    const QStringList wavs = QDir(m_dir.path()).entryList({QStringLiteral("*.wav")});
    ASSERT_EQ(1, wavs.size());
    ASSERT_EQ(1, sidecars().size());
    EXPECT_QSTRING_EQ(QFileInfo(wavs.first()).completeBaseName() +
                    QStringLiteral(".tracks.json"),
            sidecars().constFirst());
}
