#pragma once

#include <QObject>
#include <QString>
#include <QTimer>
#include <memory>

#include "preferences/usersettings.h"
#include "track/track_decl.h"

class AndyToast;
class QKeyEvent;
class QWidget;

/// andy-custom A4 (Andy 2026-12-07): "hotcue + letter". Setting a NEW hotcue
/// (pad or keyboard, never jump/activate) opens a 3-s window; the next key
/// 1 (ONE, P alias) ↓ (downbeat) C S D V K T W types the cue (M1), Enter marks
/// a loop safe / a cue checked.
/// Those keys are swallowed (the deck mapping doesn't fire); any other key or
/// the timeout closes the window silently. One instance, main thread.
class MarkerTypeWindow : public QObject {
    Q_OBJECT
  public:
    static constexpr int kWindowMs = 3000;

    MarkerTypeWindow(UserSettingsPointer pConfig, QWidget* pMainWindow);
    ~MarkerTypeWindow() override;

    /// Any thread (CueControl::hotcueSet): opens the window for that hotcue.
    static void noteHotcueSet(const TrackPointer& pTrack, int hotcueIndex, const QString& group);
    /// KeyboardEventFilter, main thread: true = the key was used (swallow it).
    static bool handleKeyPress(QKeyEvent* pEvent);

    bool isOpen() const {
        return m_pTrack != nullptr;
    }
    /// The window logic without a QKeyEvent (tests).
    bool handleKey(int qtKey, Qt::KeyboardModifiers modifiers);
    void open(const TrackPointer& pTrack, int hotcueIndex, const QString& group);
    void close();

  protected:
    bool eventFilter(QObject* pObj, QEvent* pEvent) override;

  private:
    UserSettingsPointer m_pConfig;
    std::unique_ptr<AndyToast> m_pToast;
    QTimer m_timer;
    TrackPointer m_pTrack;
    int m_hotcueIndex = -1;
    QString m_deckName;
    /// IDEA-39: the new cue got its type from its pad (Tagging mode) - the
    /// first letter replaces it; reset after that letter (then N4 toggling).
    bool m_replaceAutoType = false;
};
