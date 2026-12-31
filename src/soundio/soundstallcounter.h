#pragma once

#include <QtGlobal>

/// andy-custom CP252: decides from outside the audio callback whether a sound
/// device is dead. Fed every kTickMillis with the number of callbacks so far.
/// Counts ticks and not time: a laptop that slept or a window that hung is one
/// late tick, not a dead device.
class SoundStallCounter {
  public:
    static constexpr int kTickMillis = 500;
    /// 2 s without a callback = dead
    static constexpr int kStallTicks = 4;
    /// 5 s for a device that has just been opened or was asleep
    static constexpr int kGraceTicks = 10;
    /// A tick that comes later than this = the computer slept or Mixxx hung
    static constexpr qint64 kLateTickMillis = 2000;

    explicit SoundStallCounter(quint64 callbacks = 0)
            : m_callbacks(callbacks) {
    }

    /// ended: the stream has stopped by itself. inside: a callback is running right now,
    /// so the device is alive and the engine is what takes long.
    /// Returns true if the device is dead.
    bool tick(qint64 millisSinceLastTick, quint64 callbacks, bool inside, bool ended) {
        if (callbacks != m_callbacks) {
            m_callbacks = callbacks;
            m_playing = true;
            m_silentTicks = 0;
            m_maxSilentTicks = kStallTicks;
            // The last callbacks before the end came since the last tick
            m_dead = ended;
            return m_dead;
        }
        if (millisSinceLastTick > kLateTickMillis) {
            m_silentTicks = 0;
            m_maxSilentTicks = kGraceTicks;
            m_dead = false;
            return false;
        }
        if (inside && !ended) {
            m_silentTicks = 0;
            m_dead = false;
            return false;
        }
        ++m_silentTicks;
        m_dead = m_silentTicks >= m_maxSilentTicks ||
                (ended && m_maxSilentTicks == kStallTicks);
        return m_dead;
    }

    bool isDead() const {
        return m_dead;
    }
    /// Callbacks have come since the start or since forgetPlaying()
    bool isPlaying() const {
        return m_playing && !m_dead;
    }
    void forgetPlaying() {
        m_playing = false;
    }

  private:
    quint64 m_callbacks;
    int m_silentTicks = 0;
    int m_maxSilentTicks = kGraceTicks;
    bool m_playing = false;
    bool m_dead = false;
};
