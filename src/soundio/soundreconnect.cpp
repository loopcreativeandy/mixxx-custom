// andy-custom CP252: the part of SoundManager that notices a dead sound device and opens
// it again. Everything runs in the main thread. Nothing here chooses a device: it waits
// for the configured one, and the saved settings are never written.

#include <algorithm>
#include <array>
#include <thread>

#include "engine/sidechain/enginenetworkstream.h"
#include "soundio/soundmanager.h"
#include "soundio/soundmanagerutil.h"

namespace {

/// How long a dead stream that hasn't ended gets to do so. WASAPI ends it after 10 s
/// without an event from the device.
constexpr int kPatienceTicks = 12 * 1000 / SoundStallCounter::kTickMillis;

/// The wait before each try. Looking up the devices stops the window for a moment, so
/// not all the time; hardwareChanged() makes it quick when something is plugged in.
constexpr std::array<int, 6> kRetryMillis = {0, 1000, 2000, 3000, 5000, 10000};

constexpr int kAfterPlugMillis = 1000;

/// The other devices of a dock can come a little later than the main one
constexpr int kTriesForAllDevices = 3;

} // namespace

void SoundManager::startWatching(const SoundDevicePointer& pClockRef) {
    stopWatching();
    bool haveMain = false;
    for (const auto& pDevice : std::as_const(m_devices)) {
        const auto callbacks = pDevice->callbackCount();
        if (!callbacks) {
            // Not open, or a device that isn't called (network, "no delay" mode)
            continue;
        }
        const bool isMain = pDevice == m_pMainDevice || pDevice == pClockRef;
        haveMain = haveMain || isMain;
        m_watched.append(WatchedDevice{pDevice, SoundStallCounter(*callbacks), isMain});
    }
    if (haveMain) {
        m_lostTicks = 0;
        m_sinceLastTick.start();
        m_watchTimer.start();
    }
}

void SoundManager::stopWatching() {
    m_watchTimer.stop();
    m_watched.clear();
}

bool SoundManager::hasWatchedMain() const {
    return std::any_of(m_watched.cbegin(), m_watched.cend(), [](const auto& watched) {
        return watched.isMain;
    });
}

void SoundManager::watchTick(qint64 millisSinceLastTick) {
    bool mainDead = false;
    bool mainPlaying = hasWatchedMain();
    bool anyStuck = false;
    for (auto& watched : m_watched) {
        watched.counter.tick(millisSinceLastTick,
                watched.pDevice->callbackCount().value_or(0),
                watched.pDevice->isInsideCallback(),
                watched.pDevice->hasEnded());
        if (watched.isMain) {
            mainDead = mainDead || watched.counter.isDead();
            mainPlaying = mainPlaying && watched.counter.isPlaying();
        }
        anyStuck = anyStuck || isStuck(watched.pDevice);
    }

    if (!m_soundLost) {
        if (mainDead) {
            onSoundLost();
        }
        return;
    }

    if (mainPlaying) {
        // Opened again, or the device woke up by itself
        onSoundBack();
        return;
    }
    if (!mainDead) {
        return;
    }
    tellSoundLost();
    if (anyStuck) {
        if (++m_lostTicks < kPatienceTicks) {
            return;
        }
        qWarning() << "The dead sound device doesn't end its stream, closing it in the background";
        emit soundStuck(m_lostDeviceName);
    }
    m_watchTimer.stop();
    scheduleRetry();
}

void SoundManager::onSoundLost() {
    m_soundLost = true;
    m_soundLostTold = false;
    m_lostTicks = 0;
    m_attempts = 0;
    m_attemptsWithMain = 0;
    m_missingDevices.clear();
    m_lostSince.start();
    m_deviceNamesBefore.clear();
    const auto devices = getDeviceList(m_config.getAPI(), true, true);
    for (const auto& pDevice : devices) {
        ++m_deviceNamesBefore[pDevice->getDeviceId().name];
    }
    bool ended = true;
    for (auto& watched : m_watched) {
        watched.counter.forgetPlaying();
        if (watched.isMain && watched.counter.isDead()) {
            m_lostDeviceId = watched.pDevice->getDeviceId();
            m_lostDeviceName = watched.pDevice->getDisplayName();
            ended = ended && watched.pDevice->hasEnded();
        }
    }
    qWarning() << "Sound device lost:" << m_lostDeviceName
               << (ended ? "(its stream has ended)" : "(no callbacks any more)");
    if (!ended) {
        // Not closed yet, that could block. watchTick() sees when it ends or wakes up.
        tellSoundLost();
        return;
    }
    // Often it is there again at once (another sample rate in Windows, for example),
    // so the message only comes if the first try fails.
    m_watchTimer.stop();
    scheduleRetry();
}

void SoundManager::tellSoundLost() {
    if (!m_soundLostTold) {
        m_soundLostTold = true;
        emit soundLost(m_lostDeviceName);
    }
}

void SoundManager::scheduleRetry() {
    const auto i = std::min(static_cast<std::size_t>(m_attempts), kRetryMillis.size() - 1);
    m_retryTimer.start(kRetryMillis[i]);
}

void SoundManager::hardwareChanged() {
    if (!m_soundLost || !m_retryTimer.isActive()) {
        return;
    }
    m_attempts = std::min(m_attempts, 1);
    if (m_retryTimer.remainingTime() > kAfterPlugMillis) {
        m_retryTimer.start(kAfterPlugMillis);
    }
}

void SoundManager::tryReconnect() {
    if (!m_soundLost) {
        return;
    }
    m_retryTimer.stop();
    ++m_attempts;
    QElapsedTimer timer;
    timer.start();

    // PortAudio only sees new devices after a restart, and that needs all streams closed
    clearDeviceList(false);
    // No devicesUpdated() here, else an open settings page would lose the choice
    // of the missing device and "OK" would save that
    queryHardware();
    const QSet<SoundDeviceId> missing = m_config.followDevices(
            getDeviceList(m_config.getAPI(), true, true), m_deviceNamesBefore);

    bool mainConfigured = false;
    bool mainMissing = false;
    const auto outputs = m_config.getOutputs();
    for (auto it = outputs.cbegin(); it != outputs.cend(); ++it) {
        if (it.value().getType() == AudioPathType::Main) {
            mainConfigured = true;
            mainMissing = mainMissing || missing.contains(it.key());
        }
    }
    if (!mainConfigured) {
        mainMissing = missing.contains(m_lostDeviceId);
    }
    qInfo() << "Looked for the lost sound device, try" << m_attempts << "in"
            << timer.elapsed() << "ms:" << (mainMissing ? "not there" : "there");

    if (!mainMissing &&
            (missing.isEmpty() || ++m_attemptsWithMain >= kTriesForAllDevices)) {
        const SoundDeviceStatus status = setupDevices();
        if (hasWatchedMain()) {
            m_missingDevices.clear();
            for (const auto& id : missing) {
                m_missingDevices.append(id.name);
            }
            // watchTick() says when it really plays
            return;
        }
        qWarning() << "The sound device is there but can't be opened:"
                   << getLastErrorMessage(status);
        closeDevices(false);
    }
    openSilentEngine();
    tellSoundLost();
    scheduleRetry();
}

void SoundManager::onSoundBack() {
    m_soundLost = false;
    m_soundLostTold = false;
    m_retryTimer.stop();
    qInfo() << "Sound is back after" << m_lostSince.elapsed() << "ms, tries:" << m_attempts;
    emit soundBack(m_missingDevices);
}

bool SoundManager::isStuck(const SoundDevicePointer& pDevice) const {
    if (!m_soundLost || !pDevice->isOpen() || pDevice->hasEnded()) {
        return false;
    }
    return std::any_of(m_watched.cbegin(), m_watched.cend(), [&pDevice](const auto& watched) {
        return watched.pDevice == pDevice && watched.counter.isDead();
    });
}

void SoundManager::closeInBackground(const SoundDevicePointer& pDevice) {
    pDevice->abandon();
    m_pPendingCloses->fetch_add(1);
    std::thread([pDevice, pPendingCloses = m_pPendingCloses] {
        pDevice->close();
        pPendingCloses->fetch_sub(1);
    }).detach();
}

void SoundManager::openSilentEngine() {
    // The network device makes no sound but can run the engine. So tracks still load, the
    // decks react and a recording goes on.
    for (const auto& pDevice : std::as_const(m_devices)) {
        if (pDevice->getDeviceId().name != kNetworkDeviceInternalName) {
            continue;
        }
        pDevice->clearInputs();
        pDevice->clearOutputs();
        const AudioOutput out(AudioPathType::RecordBroadcast,
                0,
                mixxx::audio::ChannelCount::stereo(),
                0);
        if (AudioSource* pSource = m_registeredSources.value(out)) {
            pDevice->addOutput(AudioOutputBuffer(out, pSource->buffer(out).data()));
        }
        pDevice->setSampleRate(m_config.getSampleRate());
        pDevice->setConfigFramesPerBuffer(m_config.getFramesPerBuffer());
        pDevice->open(true, static_cast<int>(m_config.getSyncBuffers()));
        return;
    }
}
