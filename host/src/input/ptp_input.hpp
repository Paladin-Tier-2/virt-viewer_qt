#pragma once

#include "input/evdev_touchpad.hpp"
#include "input/ptp_model.hpp"
#include "input/raw_ptp_model.hpp"
#include "unique_fd.hpp"

#include <QLocalSocket>
#include <QObject>
#include <QSocketNotifier>
#include <QString>
#include <QTcpSocket>
#include <QTimer>

#include <cstdint>
#include <memory>
#include <optional>

class QNativeGestureEvent;
class QWheelEvent;

namespace vqt {

// Routes touchpad input to the native QEMU Precision Touchpad device.
class PtpInput final : public QObject {
  public:
    explicit PtpInput(bool invertScroll, bool logGestures, const QString &configPath = {});
    ~PtpInput() override;

    bool hasRawTouchpad() const noexcept { return rawModel_.has_value(); }

    void setRawTargetActive(bool active);
    void setRefreshMilliHz(std::uint32_t refreshMilliHz);
    bool wheel(QWheelEvent *event);
    bool nativeGesture(QNativeGestureEvent *event);
    void cancel();

  private:
    friend struct PtpInputTestAccess;
    enum class FrameSource {
        Wayland,
        Evdev,
        Resample,
        Keepalive
    };

    static std::uint64_t nowNs();
    void initRawTouchpad(const ptp::ModelConfig &config);
    void onRawSync(const ptp::RawSlotSnapshot &slots);
    void onResampleTick();
    void updateResampleTimer();
    void sendFrames(const std::vector<ptp::Frame> &frames, FrameSource source);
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
    bool tcp_             = false;
    QTimer keepalive_{this};
    QTimer rawKeepalive_{this};
    QTimer noPhaseEnd_{this};
    QTimer inactivity_{this};
    UniqueFd resampleFd_;
    QSocketNotifier *resampleNotifier_ = nullptr;
    std::uint64_t resamplePeriodNs_    = 0;
    std::uint64_t armedPeriodNs_       = 0;
    bool resampleArmed_                = false;
    bool resampleDisabled_             = false;
    bool logGestures_;
};

} // namespace vqt
