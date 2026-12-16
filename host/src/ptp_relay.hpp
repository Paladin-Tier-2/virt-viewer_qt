#pragma once

#include "ptp_model.hpp"

#include <QLocalSocket>
#include <QObject>
#include <QTimer>

class QNativeGestureEvent;
class QWheelEvent;

namespace vqt {

// Experimental transport to the verified standalone USB-redirection device.
class PtpRelay final : public QObject {
public:
    explicit PtpRelay(bool invertScroll, bool logGestures);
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
    QTimer keepalive_;
    QTimer noPhaseEnd_;
    QTimer inactivity_;
    bool logGestures_;
};

} // namespace vqt
