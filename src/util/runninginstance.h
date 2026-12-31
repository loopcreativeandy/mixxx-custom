#pragma once

#include <QLockFile>
#include <QString>
#include <memory>

namespace mixxx {

/// andy-custom CP252: notices that a Mixxx already runs with the same settings folder,
/// also one that hangs without a window. Two at once take the sound device and the log
/// files from each other.
class RunningInstance {
  public:
    explicit RunningInstance(const QString& settingsPath);

    /// true = we are the only one, or nobody can tell (read-only folder).
    /// What a crash has left behind doesn't count, only a process that still runs.
    bool claim();

    /// The process that is in the way, after claim() returned false. 0 = unknown
    qint64 otherProcessId() const {
        return m_otherProcessId;
    }

  private:
    std::unique_ptr<QLockFile> m_pLockFile;
    qint64 m_otherProcessId = 0;
};

/// Asks what to do if another one runs. false = don't start.
bool askIfAlreadyRunning(RunningInstance* pInstance);

} // namespace mixxx
