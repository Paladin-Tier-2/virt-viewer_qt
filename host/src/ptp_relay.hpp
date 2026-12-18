#pragma once

#include "ptp_model.hpp"

#include <QLocalSocket>
#include <QObject>
#include <QTimer>
#include <QTcpSocket>
#include <QString>

class QNativeGestureEvent;
class QWheelEvent;

namespace vqt {

// Gesture routing shared by the standalone relay and native QEMU device.
class PtpRelay final : public QObject {
public:
    explicit PtpRelay(bool invertScroll, bool logGestures,
                      bool native = false, const QString &configPath = {});
    ~PtpRelay() override;
    bool wheel(QWheelEvent *event);
    bool nativeGesture(QNativeGestureEvent *event);
    void cancel();

private:
    static std::uint64_t nowNs();
    void sendFrames(const std::vector<ptp::Frame>& frames);
    void reset();
    void finishPan();
    void noteInput();

    ptp::PtpContactModel model_;
    // Move the entire transport and its timers with the relay after startup.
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

