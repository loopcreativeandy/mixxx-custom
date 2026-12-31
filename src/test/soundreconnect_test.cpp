#include <gtest/gtest.h>

#include <QElapsedTimer>
#include <QFile>
#include <QSemaphore>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <atomic>
#include <memory>

#include "control/controlindicatortimer.h"
#include "effects/effectsmanager.h"
#include "engine/channelhandle.h"
#include "engine/enginemixer.h"
#include "soundio/sounddevice.h"
#include "soundio/soundmanager.h"
#include "soundio/soundstallcounter.h"
#include "test/mixxxtest.h"
#include "util/cmdlineargs.h"

namespace {

const QString kApi = QStringLiteral("Fake API");
const QString kUsbName = QStringLiteral("USB interface");
const QString kLaptopName = QStringLiteral("Laptop speakers");
constexpr int kTick = SoundStallCounter::kTickMillis;

/// What a device does on the outside, survives a new search for devices
struct FakeState {
    QString name;
    std::atomic<quint64> callbacks = 0;
    std::atomic<bool> ended = false;
    std::atomic<int> opened = 0;
    std::atomic<bool> abandoned = false;
    bool closeBlocks = false;
    bool openFails = false;
    QSemaphore letGo;
};

class FakeDevice : public SoundDevice {
  public:
    FakeDevice(UserSettingsPointer pConfig,
            SoundManager* pSoundManager,
            std::shared_ptr<FakeState> pState,
            int index)
            : SoundDevice(pConfig, pSoundManager),
              m_pState(std::move(pState)) {
        m_deviceId.name = m_pState->name;
        m_deviceId.portAudioIndex = index;
        m_strDisplayName = m_pState->name;
        m_hostAPI = kApi;
        m_numOutputChannels = mixxx::audio::ChannelCount::stereo();
    }
    SoundDeviceStatus open(bool, int) override {
        if (m_pState->openFails) {
            return SoundDeviceStatus::Error;
        }
        m_open = true;
        m_pState->ended = false;
        ++m_pState->opened;
        return SoundDeviceStatus::Ok;
    }
    bool isOpen() const override {
        return m_open;
    }
    SoundDeviceStatus close() override {
        if (m_pState->closeBlocks && !m_pState->ended) {
            m_pState->letGo.acquire();
        }
        m_open = false;
        return SoundDeviceStatus::Ok;
    }
    void readProcess(SINT) override {
    }
    void writeProcess(SINT) override {
    }
    QString getError() const override {
        return QStringLiteral("fake error");
    }
    mixxx::audio::SampleRate getDefaultSampleRate() const override {
        return mixxx::audio::SampleRate(44100);
    }
    std::optional<quint64> callbackCount() const override {
        return m_open ? std::optional<quint64>(m_pState->callbacks.load()) : std::nullopt;
    }
    bool hasEnded() const override {
        return m_open && m_pState->ended;
    }
    void abandon() override {
        m_pState->abandoned = true;
    }

  private:
    const std::shared_ptr<FakeState> m_pState;
    std::atomic<bool> m_open = false;
};

class FakeSoundManager : public SoundManager {
  public:
    using SoundManager::m_config;
    using SoundManager::m_devices;
    using SoundManager::m_retryTimer;
    using SoundManager::m_watchTimer;
    using SoundManager::SoundManager;
    using SoundManager::tryReconnect;
    using SoundManager::watchTick;

    void queryHardware() override {
        m_hostApis = {kApi};
        int index = firstIndex;
        for (const auto& pState : std::as_const(plugged)) {
            m_devices.append(SoundDevicePointer(
                    new FakeDevice(pUserSettings, this, pState, index++)));
        }
        queryDevicesMixxx();
    }

    SoundDevicePointer device(const QString& name) const {
        for (const auto& pDevice : m_devices) {
            if (pDevice->getDeviceId().name == name) {
                return pDevice;
            }
        }
        return {};
    }
    bool silentEngineRuns() const {
        return device(kNetworkDeviceInternalName)->isOpen();
    }

    UserSettingsPointer pUserSettings;
    QList<std::shared_ptr<FakeState>> plugged;
    int firstIndex = 0;
};

AudioOutput output(AudioPathType type) {
    return AudioOutput(type, 0, mixxx::audio::ChannelCount::stereo(), 0);
}

} // namespace

// ANDY'S WISH (2026-12-30): "It should only tell me that it's disconnected and try to
// connect again automatically. But it should never put the sound somewhere else where I
// didn't say that it should go."
class SoundReconnectTest : public MixxxTest {
  protected:
    void SetUp() override {
        m_settingsPathBefore = CmdlineArgs::Instance().getSettingsPath();
        CmdlineArgs::Instance().setSettingsPath(m_settingsDir.path());
        auto pChannelHandleFactory = std::make_shared<ChannelHandleFactory>();
        m_pEffectsManager = std::make_shared<EffectsManager>(m_pConfig, pChannelHandleFactory);
        m_pEngine = std::make_shared<EngineMixer>(m_pConfig,
                QStringLiteral("[Master]"),
                m_pEffectsManager.get(),
                pChannelHandleFactory,
                true);
        m_pSound = std::make_unique<FakeSoundManager>(m_pConfig, m_pEngine.get());
        m_pSound->pUserSettings = m_pConfig;
        m_pEngine->registerNonEngineChannelSoundIO(
                gsl::make_not_null<SoundManager*>(m_pSound.get()));
        m_pLost = std::make_unique<QSignalSpy>(m_pSound.get(), &SoundManager::soundLost);
        m_pStuck = std::make_unique<QSignalSpy>(m_pSound.get(), &SoundManager::soundStuck);
        m_pBack = std::make_unique<QSignalSpy>(m_pSound.get(), &SoundManager::soundBack);

        m_pUsb->name = kUsbName;
        m_pLaptop->name = kLaptopName;
        m_pSound->plugged = {m_pLaptop, m_pUsb};
        m_pSound->clearAndQueryDevices();
        m_pSound->m_config.setAPI(kApi);
        m_pSound->m_config.clearOutputs();
        m_pSound->m_config.clearInputs();
        m_pSound->m_config.addOutput(id(kUsbName), output(AudioPathType::Main));
    }

    void TearDown() override {
        m_pUsb->letGo.release(100);
        m_pLost.reset();
        m_pStuck.reset();
        m_pBack.reset();
        m_pSound.reset();
        m_pEngine.reset();
        m_pEffectsManager.reset();
        CmdlineArgs::Instance().setSettingsPath(m_settingsPathBefore);
    }

    SoundDeviceId id(const QString& name) const {
        return m_pSound->device(name)->getDeviceId();
    }

    void startPlaying() {
        ASSERT_EQ(SoundDeviceStatus::Ok, m_pSound->setupDevices());
        ASSERT_TRUE(m_pSound->m_watchTimer.isActive());
        m_pSound->m_config.writeToDisk();
        m_savedConfig = savedConfig();
        ASSERT_FALSE(m_savedConfig.isEmpty());
        play();
        ASSERT_FALSE(m_pSound->isSoundLost());
    }

    void play() {
        ++m_pUsb->callbacks;
        ++m_pLaptop->callbacks;
        m_pSound->watchTick(kTick);
    }

    void silentTicks(int ticks) {
        for (int i = 0; i < ticks; ++i) {
            ++m_pLaptop->callbacks;
            m_pSound->watchTick(kTick);
        }
    }

    void unplug() {
        m_pSound->plugged = {m_pLaptop};
        m_pUsb->ended = true;
    }

    QByteArray savedConfig() const {
        QFile file(m_settingsDir.filePath(QStringLiteral("soundconfig.xml")));
        return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
    }

    QTemporaryDir m_settingsDir;
    QString m_settingsPathBefore;
    std::shared_ptr<EffectsManager> m_pEffectsManager;
    std::shared_ptr<EngineMixer> m_pEngine;
    std::unique_ptr<FakeSoundManager> m_pSound;
    std::unique_ptr<QSignalSpy> m_pLost;
    std::unique_ptr<QSignalSpy> m_pStuck;
    std::unique_ptr<QSignalSpy> m_pBack;
    std::shared_ptr<FakeState> m_pUsb = std::make_shared<FakeState>();
    std::shared_ptr<FakeState> m_pLaptop = std::make_shared<FakeState>();
    QByteArray m_savedConfig;
};

TEST_F(SoundReconnectTest, UnpluggedAndPluggedInAgain) {
    startPlaying();
    unplug();
    m_pSound->watchTick(kTick);
    EXPECT_TRUE(m_pSound->isSoundLost());
    ASSERT_TRUE(m_pSound->m_retryTimer.isActive());

    // He is told once, however often it tries
    for (int i = 0; i < 5; ++i) {
        m_pSound->tryReconnect();
        EXPECT_TRUE(m_pSound->m_retryTimer.isActive());
        // Tracks can still load
        EXPECT_TRUE(m_pSound->silentEngineRuns());
    }
    ASSERT_EQ(1, m_pLost->count());
    EXPECT_QSTRING_EQ(kUsbName, m_pLost->first().first().toString());
    // Never the sound on another device
    EXPECT_EQ(0, m_pLaptop->opened);

    // Plugged in again, and PortAudio counts differently now
    m_pSound->plugged = {m_pUsb, m_pLaptop};
    m_pSound->firstIndex = 7;
    m_pSound->tryReconnect();
    const auto pDevice = m_pSound->device(kUsbName);
    EXPECT_TRUE(pDevice->isOpen());
    ASSERT_EQ(1, pDevice->outputs().size());
    EXPECT_EQ(AudioPathType::Main, pDevice->outputs().first().getType());
    // Only when it really plays
    EXPECT_EQ(0, m_pBack->count());
    play();
    EXPECT_EQ(1, m_pBack->count());
    EXPECT_FALSE(m_pSound->isSoundLost());
    EXPECT_FALSE(m_pSound->m_retryTimer.isActive());
    EXPECT_EQ(0, m_pLaptop->opened);
    EXPECT_EQ(m_savedConfig, savedConfig());

    // The same once more
    unplug();
    m_pSound->watchTick(kTick);
    m_pSound->tryReconnect();
    EXPECT_EQ(2, m_pLost->count());
}

TEST_F(SoundReconnectTest, ShortInterruptionNeedsNoMessage) {
    startPlaying();
    m_pUsb->ended = true;
    m_pSound->watchTick(kTick);
    m_pSound->tryReconnect();
    play();
    EXPECT_FALSE(m_pSound->isSoundLost());
    EXPECT_EQ(2, m_pUsb->opened);
    EXPECT_EQ(0, m_pLost->count());
}

TEST_F(SoundReconnectTest, DeviceIsThereButCannotBeOpenedYet) {
    startPlaying();
    m_pUsb->ended = true;
    m_pUsb->openFails = true;
    m_pSound->watchTick(kTick);
    m_pSound->tryReconnect();
    EXPECT_EQ(1, m_pLost->count());
    EXPECT_TRUE(m_pSound->silentEngineRuns());
    EXPECT_TRUE(m_pSound->m_retryTimer.isActive());
    m_pUsb->openFails = false;
    m_pSound->tryReconnect();
    play();
    EXPECT_EQ(1, m_pBack->count());
}

TEST_F(SoundReconnectTest, TwinOfTheLostDeviceIsNotTaken) {
    auto pTwin = std::make_shared<FakeState>();
    pTwin->name = kUsbName;
    m_pSound->plugged = {m_pUsb, pTwin};
    m_pSound->clearAndQueryDevices();
    m_pSound->m_config.clearOutputs();
    m_pSound->m_config.addOutput(id(kUsbName), output(AudioPathType::Main));
    startPlaying();
    EXPECT_EQ(1, m_pUsb->opened);

    m_pSound->plugged = {pTwin};
    m_pUsb->ended = true;
    m_pSound->watchTick(kTick);
    for (int i = 0; i < 5; ++i) {
        m_pSound->tryReconnect();
    }
    EXPECT_EQ(0, pTwin->opened);
    EXPECT_EQ(1, m_pLost->count());
}

TEST_F(SoundReconnectTest, HangingDeviceDoesNotHangMixxx) {
    m_pUsb->closeBlocks = true;
    startPlaying();
    silentTicks(SoundStallCounter::kStallTicks);
    // Told after 2 s, but not touched yet: it may wake up
    EXPECT_EQ(1, m_pLost->count());
    EXPECT_FALSE(m_pUsb->abandoned);
    for (int i = 0; i < 100 && m_pSound->m_watchTimer.isActive(); ++i) {
        silentTicks(1);
    }
    EXPECT_EQ(1, m_pStuck->count());
    ASSERT_TRUE(m_pSound->m_retryTimer.isActive());

    // close() of the old one blocks in the background, a new one is opened meanwhile
    m_pSound->tryReconnect();
    EXPECT_TRUE(m_pUsb->abandoned);
    EXPECT_EQ(2, m_pUsb->opened);
    play();
    EXPECT_EQ(1, m_pBack->count());
}

TEST_F(SoundReconnectTest, QuitWithAHangingDevice) {
    m_pUsb->closeBlocks = true;
    startPlaying();
    silentTicks(SoundStallCounter::kStallTicks);
    ASSERT_TRUE(m_pSound->isSoundLost());
    // Would never return (his Mixxx was still there 7 minutes later)
    m_pLost.reset();
    m_pStuck.reset();
    m_pBack.reset();
    m_pSound.reset();
    EXPECT_TRUE(m_pUsb->abandoned);
}

TEST_F(SoundReconnectTest, DeviceWakesUpByItself) {
    startPlaying();
    silentTicks(6);
    EXPECT_EQ(1, m_pLost->count());
    play();
    EXPECT_EQ(1, m_pBack->count());
    EXPECT_EQ(1, m_pUsb->opened);
    EXPECT_FALSE(m_pSound->isSoundLost());
}

TEST_F(SoundReconnectTest, HeadphoneDeviceComesLaterOrNotAtAll) {
    m_pSound->m_config.addOutput(id(kLaptopName), output(AudioPathType::Headphones));
    startPlaying();
    m_pSound->plugged = {};
    m_pUsb->ended = true;
    m_pSound->watchTick(kTick);
    m_pSound->tryReconnect();

    // The main device alone: waits for the other one, but not forever
    m_pSound->plugged = {m_pUsb};
    m_pSound->tryReconnect();
    EXPECT_EQ(1, m_pUsb->opened);
    m_pSound->tryReconnect();
    m_pSound->tryReconnect();
    EXPECT_EQ(2, m_pUsb->opened);
    play();
    ASSERT_EQ(1, m_pBack->count());
    EXPECT_EQ(QStringList{kLaptopName}, m_pBack->first().first().toStringList());
    // Still configured
    EXPECT_EQ(2, m_pSound->getConfig().getOutputs().size());
}

TEST_F(SoundReconnectTest, HePicksAnotherDeviceMeanwhile) {
    startPlaying();
    SoundManagerConfig config = m_pSound->getConfig();
    const SoundDeviceId laptopBefore = id(kLaptopName);
    unplug();
    m_pSound->watchTick(kTick);
    m_pSound->firstIndex = 3;
    m_pSound->tryReconnect();

    // The settings page still has the old number of the device
    config.clearOutputs();
    config.addOutput(laptopBefore, output(AudioPathType::Main));
    EXPECT_EQ(SoundDeviceStatus::Ok, m_pSound->setConfig(config));
    EXPECT_TRUE(m_pSound->device(kLaptopName)->isOpen());
    EXPECT_FALSE(m_pSound->isSoundLost());
    EXPECT_FALSE(m_pSound->m_retryTimer.isActive());
    EXPECT_EQ(1, m_pBack->count());
    EXPECT_NE(m_savedConfig, savedConfig());
}

TEST_F(SoundReconnectTest, PluggingSomethingInTriesSooner) {
    startPlaying();
    m_pSound->hardwareChanged();
    EXPECT_FALSE(m_pSound->m_retryTimer.isActive());
    unplug();
    m_pSound->watchTick(kTick);
    for (int i = 0; i < 8; ++i) {
        m_pSound->tryReconnect();
    }
    EXPECT_GT(m_pSound->m_retryTimer.interval(), 5000);
    m_pSound->hardwareChanged();
    EXPECT_LE(m_pSound->m_retryTimer.interval(), 1000);
}

TEST(SoundStallCounterTest, TwoSecondsOfSilence) {
    SoundStallCounter counter;
    EXPECT_FALSE(counter.tick(kTick, 1, false, false));
    EXPECT_FALSE(counter.tick(kTick, 1, false, false));
    EXPECT_FALSE(counter.tick(kTick, 1, false, false));
    EXPECT_FALSE(counter.tick(kTick, 1, false, false));
    EXPECT_TRUE(counter.tick(kTick, 1, false, false));
}

TEST(SoundStallCounterTest, AfterSleepItGetsMoreTime) {
    SoundStallCounter counter;
    counter.tick(kTick, 1, false, false);
    // The laptop slept for an hour, the device needs a while and may have ended
    EXPECT_FALSE(counter.tick(3600 * 1000, 1, false, true));
    for (int i = 0; i < SoundStallCounter::kGraceTicks - 1; ++i) {
        EXPECT_FALSE(counter.tick(kTick, 1, false, true));
    }
    EXPECT_TRUE(counter.tick(kTick, 1, false, true));
}

TEST(SoundStallCounterTest, SlowEngineIsNotADeadDevice) {
    SoundStallCounter counter;
    counter.tick(kTick, 1, true, false);
    for (int i = 0; i < 100; ++i) {
        EXPECT_FALSE(counter.tick(kTick, 1, true, false));
    }
}

TEST(SoundStallCounterTest, EndedStreamIsDeadAtOnce) {
    SoundStallCounter counter;
    counter.tick(kTick, 1, false, false);
    EXPECT_TRUE(counter.tick(kTick, 1, false, true));
}
