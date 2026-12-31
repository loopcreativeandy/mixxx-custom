#if defined(__WINDOWS__)

#include <QAbstractNativeEventFilter>
#include <functional>
#include <utility>

class WindowsEventHandler : public QAbstractNativeEventFilter {
  public:
    /// andy-custom CP235: called when a drive was plugged in or out, once for every
    /// window and partition.
    /// hardwareChanged (CP252): anything was plugged in or out, comes several times.
    WindowsEventHandler(std::function<void()> volumesChanged,
            std::function<void()> hardwareChanged)
            : m_volumesChanged(std::move(volumesChanged)),
              m_hardwareChanged(std::move(hardwareChanged)) {
    }
    ~WindowsEventHandler() override = default;
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
    bool nativeEventFilter(const QByteArray& eventType, void* message, long* result) override;
#else
    bool nativeEventFilter(const QByteArray& eventType, void* message, qintptr* result) override;
#endif

  private:
    const std::function<void()> m_volumesChanged;
    const std::function<void()> m_hardwareChanged;
};

#endif
