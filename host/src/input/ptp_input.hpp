#pragma once

#include "input/ptp_model.hpp"

#include <QLocalSocket>
#include <QObject>
#include <QTimer>
#include <QTcpSocket>
#include <QString>

class QNativeGestureEvent;
class QWheelEvent;

namespace vqt {

// Routes Qt gestures to the native QEMU Precision Touchpad device.
class PtpInput final : public QObject {
public:
    explicit PtpInput(bool invertScroll, bool logGestures,
                      const QString &configPath = {});
    ~PtpInput() override;
    bool wheel(QWheelEvent *event);
    bool nativeGesture(QNativeGestureEvent *event);
    void cancel();

private:
    static std::uint64_t nowNs();
    void sendFrames(const std::vector<ptp::Frame>& frames, bool keepalive = false);
    void reset();
    void finishPan();
    void finishActive();
    void noteInput();

    ptp::PtpContactModel model_;
    // Move the entire transport and its timers with the input handler after startup.
    QLocalSocket socket_{this};
    QTcpSocket nativeSocket_{this};
    QIODevice *transport_ = nullptr;
    bool tcp_ = false;
    QTimer keepalive_{this};
    QTimer noPhaseEnd_{this};
    QTimer inactivity_{this};
    bool logGestures_;
};

} // namespace vqt

