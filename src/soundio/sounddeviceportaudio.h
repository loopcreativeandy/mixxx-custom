#pragma once

#include <portaudio.h>

#include <QString>
#include <atomic>
#include <condition_variable>
#include <memory>

#include "control/pollingcontrolproxy.h"
#include "soundio/audiojittertrace.h"
#include "soundio/sounddevice.h"
#include "soundio/soundmanagerconfig.h"
#include "util/duration.h"
#include "util/fifo.h"
#include "util/performancetimer.h"

class SoundManager;

class SoundDevicePortAudio : public SoundDevice {
  public:
    SoundDevicePortAudio(UserSettingsPointer config,
            SoundManager* sm,
            const PaDeviceInfo* deviceInfo,
            PaHostApiTypeId deviceTypeId,
            unsigned int devIndex);
    ~SoundDevicePortAudio() override;

    SoundDeviceStatus open(bool isClkRefDevice, int syncBuffers) override;
    bool isOpen() const override;
    SoundDeviceStatus close() override;
    void readProcess(SINT framesPerBuffer) override;
    void writeProcess(SINT framesPerBuffer) override;
    QString getError() const override;
    std::optional<quint64> callbackCount() const override;
    bool isInsideCallback() const override;
    bool hasEnded() const override;
    void abandon() override;

    // This callback function gets called every time the sound device runs out of
    // samples (ie. when it needs more sound to play)
    int callbackProcess(const SINT framesPerBuffer,
                        CSAMPLE *output, const CSAMPLE* in,
                        const PaStreamCallbackTimeInfo *timeInfo,
                        PaStreamCallbackFlags statusFlags);
    // Same as above but with drift correction
    int callbackProcessDrift(const SINT framesPerBuffer,
                        CSAMPLE *output, const CSAMPLE* in,
                        const PaStreamCallbackTimeInfo *timeInfo,
                        PaStreamCallbackFlags statusFlags);
    // The same as above but drives the MixxEngine
    int callbackProcessClkRef(const SINT framesPerBuffer,
                        CSAMPLE *output, const CSAMPLE* in,
                        const PaStreamCallbackTimeInfo *timeInfo,
                        PaStreamCallbackFlags statusFlags);

    // Callback called once the process callback returns paAbort.
    void finishedCallback();

    mixxx::audio::SampleRate getDefaultSampleRate() const override {
        return mixxx::audio::SampleRate::fromDouble(m_deviceInfo.defaultSampleRate);
    }

  private:
    void updateCallbackEntryToDacTime(
            SINT framesPerBuffer, const PaStreamCallbackTimeInfo* timeInfo);
    void updateAudioLatencyUsage(const SINT framesPerBuffer);

    void makeStreamInactiveAndWait();

    // PortAudio stream for this device.
    std::atomic<PaStream*> m_pStream;
    // Information about this device. A copy (andy-custom CP252): the one of PortAudio is
    // gone after Pa_Terminate(), its name is not used here.
    const PaDeviceInfo m_deviceInfo;
    const PaHostApiTypeId m_deviceTypeId;
    // Description of the output stream going to the soundcard.
    PaStreamParameters m_outputParams;
    // Description of the input stream coming from the soundcard.
    PaStreamParameters m_inputParams;
    std::unique_ptr<FIFO<CSAMPLE>> m_outputFifo;
    std::unique_ptr<FIFO<CSAMPLE>> m_inputFifo;
    // Per-callback timing trace for dropout forensics; alive while the
    // stream is open.
    std::unique_ptr<AudioJitterTrace> m_jitterTrace;
    bool m_outputDrift;
    bool m_inputDrift;

    // A string describing the last PortAudio error to occur.
    QString m_lastError;
    // Whether we have set the thread priority to realtime or not.
    bool m_bSetThreadPriority;
    PollingControlProxy m_audioLatencyUsage;
    PollingControlProxy m_audioLatencyUsagePeak;
    PollingControlProxy m_audioLatencyState;
    PollingControlProxy m_audioLatencyOverload;
    mixxx::Duration m_timeInAudioCallback;
    // Worst per-callback deadline occupancy seen since the last update tick.
    double m_maxCallbackUsage;
    // Counts down update ticks so a single spike stays visible for a while.
    int m_peakWarningTicks;
    int m_framesSinceAudioLatencyUsageUpdate;
    int m_syncBuffers;
    int m_invalidTimeInfoCount;
    PerformanceTimer m_clkRefTimer;
    PaTime m_lastCallbackEntrytoDacSecs;
    std::atomic<int> m_callbackResult;
    std::mutex m_finishedMutex;
    std::condition_variable m_finishedCV;
    bool m_bFinished;

    // Goes up when a callback starts and when it ends, so odd = one is running
    std::atomic<quint64> m_callbackEdges;
    std::atomic<bool> m_usesCallback;
    std::atomic<bool> m_abandoned;
};
