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
    QLocalSocket socket_;
    QTcpSocket nativeSocket_;
    QIODevice *transport_ = nullptr;
    bool tcp_ = false;
    QTimer keepalive_;
    QTimer noPhaseEnd_;
    QTimer inactivity_;
    bool logGestures_;
};

} // namespace vqt

