#pragma once

#include "input/evdev_touchpad.hpp"
#include "input/ptp_model.hpp"
#include "input/raw_ptp_model.hpp"

#include <QLocalSocket>
#include <QObject>
#include <QTimer>
#include <QTcpSocket>
#include <QString>

#include <memory>
#include <optional>

class QNativeGestureEvent;
class QWheelEvent;

namespace vqt {

// Routes touchpad input to the native QEMU Precision Touchpad device.
class PtpInput final : public QObject {
public:
    explicit PtpInput(bool invertScroll, bool logGestures,
                      const QString &configPath = {});
    ~PtpInput() override;
    bool hasRawTouchpad() const noexcept { return rawTouchpad_ != nullptr; }
    void setRawTargetActive(bool active);
    bool wheel(QWheelEvent *event);
    bool nativeGesture(QNativeGestureEvent *event);
    void finishActive();
    void cancel();

private:
    enum class FrameSource { Wayland, Evdev, Keepalive };

    static std::uint64_t nowNs();
    void initRawTouchpad(const ptp::ModelConfig &config);
    void sendFrames(const std::vector<ptp::Frame>& frames, FrameSource source);
    void reset();
    void finishPan();
    void noteInput();

    ptp::PtpContactModel model_;
    std::unique_ptr<EvdevTouchpad> rawTouchpad_;
    std::optional<ptp::RawPtpModel> rawModel_;
    bool rawTargetActive_ = false;
    // Move the entire transport and its timers with the input handler after startup.
    QLocalSocket socket_{this};
    QTcpSocket nativeSocket_{this};
    QIODevice *transport_ = nullptr;
    bool tcp_ = false;
    QTimer keepalive_{this};
    QTimer rawKeepalive_{this};
    QTimer noPhaseEnd_{this};
    QTimer inactivity_{this};
    bool logGestures_;
};

} // namespace vqt

