#include "util/runninginstance.h"

#include <QCoreApplication>
#include <QDir>
#include <QMessageBox>
#include <QPushButton>

namespace mixxx {

RunningInstance::RunningInstance(const QString& settingsPath) {
    const QDir dir(settingsPath);
    // The folder doesn't exist before the very first start
    dir.mkpath(QStringLiteral("."));
    m_pLockFile = std::make_unique<QLockFile>(
            dir.filePath(QStringLiteral("andy_running.lock")));
    // Only a dead process makes it invalid, never its age
    m_pLockFile->setStaleLockTime(0);
}

bool RunningInstance::claim() {
    m_otherProcessId = 0;
    if (m_pLockFile->isLocked() || m_pLockFile->tryLock(0)) {
        return true;
    }
    if (m_pLockFile->error() != QLockFile::LockFailedError) {
        return true;
    }
    QString host;
    QString application;
    m_pLockFile->getLockInfo(&m_otherProcessId, &host, &application);
    return false;
}

bool askIfAlreadyRunning(RunningInstance* pInstance) {
    const auto tr = [](const char* text) {
        return QCoreApplication::translate("RunningInstance", text);
    };
    while (!pInstance->claim()) {
        QMessageBox box;
        box.setIcon(QMessageBox::Warning);
        box.setWindowTitle(tr("Mixxx is already running"));
        box.setText(tr("Another Mixxx is still running with the same settings."));
        QString info = tr(
                "If you don't see its window, it is hanging: end it in the Task Manager "
                "(Details), then click \"Check again\". Two at once take the sound device and "
                "the log files from each other.");
        if (pInstance->otherProcessId() > 0) {
            info += QStringLiteral("\n\n") +
                    tr("Process number (PID): %1").arg(pInstance->otherProcessId());
        }
        box.setInformativeText(info);
        const QPushButton* pAgain = box.addButton(tr("Check again"), QMessageBox::AcceptRole);
        const QPushButton* pStart = box.addButton(tr("Start anyway"), QMessageBox::DestructiveRole);
        QPushButton* pQuit = box.addButton(tr("Don't start"), QMessageBox::RejectRole);
        box.setEscapeButton(pQuit);
        box.exec();
        if (box.clickedButton() == pStart) {
            return true;
        }
        if (box.clickedButton() != pAgain) {
            return false;
        }
    }
    return true;
}

} // namespace mixxx
