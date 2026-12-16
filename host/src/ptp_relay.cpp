#include "ptp_relay.hpp"

#include <QByteArray>
#include <QDebug>
#include <QtGlobal>
#include <QInputDevice>
#include <QNativeGestureEvent>
#include <QStandardPaths>
#include <QWheelEvent>

#include <chrono>
#include <cmath>
#include <stdexcept>

namespace vqt {
namespace {
constexpr qint64 MaxQueuedBytes = 64 * ptp::FrameSize;

ptp::ModelConfig modelConfig(bool invertScroll) {
    ptp::ModelConfig config{.invertScroll = invertScroll};
    const QByteArray value = qgetenv("VQT_PTP_PAN_GAIN");
    if (value.isNull()) {
        return config;
    }
    bool ok = false;
    const float gain = value.toFloat(&ok);
    if (!ok || !std::isfinite(gain) || gain < 0.02F || gain > 0.5F) {
        throw std::runtime_error("VQT_PTP_PAN_GAIN must be a number in [0.02, 0.5] mm/px");
    }
    config.panGainMmPerPx = gain;
    return config;
}
}

PtpRelay::PtpRelay(bool invertScroll, bool logGestures)
    : model_(modelConfig(invertScroll)),
      logGestures_(logGestures) {
    const auto runtime = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    if (runtime.isEmpty()) {
        throw std::runtime_error("PTP relay needs a user runtime directory");
    }
    socket_.connectToServer(runtime + QStringLiteral("/vqt-ptp-relay.sock"));
    if (!socket_.waitForConnected(1500)) {
        throw std::runtime_error("Start tools/live_ptp_relay.py before using --ptp-relay: "
                                 + socket_.errorString().toStdString());
    }
    connect(&socket_, &QLocalSocket::disconnected, this, [this] {
        reset();
        qWarning() << "PTP relay disconnected; restart the experimental viewer to reconnect";
    });
    keepalive_.setInterval(100);
    keepalive_.setTimerType(Qt::PreciseTimer);
    connect(&keepalive_, &QTimer::timeout, this, [this] {
        sendFrames(model_.onKeepalive(nowNs()));
    });
    noPhaseEnd_.setSingleShot(true);
    noPhaseEnd_.setInterval(160);
    connect(&noPhaseEnd_, &QTimer::timeout, this, [this] { finishPan(); });
    // Avoid indefinitely holding virtual contacts when a compositor loses End.
    inactivity_.setSingleShot(true);
    inactivity_.setInterval(750);
    connect(&inactivity_, &QTimer::timeout, this, [this] { cancel(); });
    qInfo() << "Experimental PTP relay connected; pan gain="
            << model_.config().panGainMmPerPx << "mm/px";
}

PtpRelay::~PtpRelay() {
    QObject::disconnect(&socket_, nullptr, this, nullptr);
}

std::uint64_t PtpRelay::nowNs() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

void PtpRelay::reset() {
    model_.onCancel(nowNs());
    keepalive_.stop();
    noPhaseEnd_.stop();
    inactivity_.stop();
}

void PtpRelay::sendFrames(const std::vector<ptp::Frame>& frames) {
    if (socket_.state() != QLocalSocket::ConnectedState) {
        reset();
        return;
    }
    for (const auto& frame : frames) {
        if (logGestures_ && frame.contactCount == 2) {
            const auto& a = frame.contacts[0];
            const auto& b = frame.contacts[1];
            const bool atHorizontalLimit =
                a.x == 120 || b.x == ptp::DefaultMaxX - 120;
            const bool atVerticalLimit =
                a.y == 120 || a.y == ptp::DefaultMaxY - 120;
            qInfo() << "[ptp] HID" << "ids=" << int(a.id) << int(b.id)
                    << "tip=" << a.tipSwitch << b.tipSwitch
                    << "confidence=" << a.confidence << b.confidence
                    << "xy=" << a.x << a.y << b.x << b.y
                    << "x-limit=" << atHorizontalLimit
                    << "y-limit=" << atVerticalLimit;
        }
        const auto encoded = ptp::encodeFrame(frame);
        const auto* bytes = std::get_if<ptp::WireBytes>(&encoded);
        if (!bytes || socket_.bytesToWrite() + static_cast<qint64>(ptp::FrameSize) > MaxQueuedBytes ||
            socket_.write(reinterpret_cast<const char*>(bytes->data()),
                          static_cast<qint64>(bytes->size())) != static_cast<qint64>(bytes->size())) {
            qWarning() << "PTP relay rejected frame or exceeded queue limit";
            socket_.abort();
            reset();
            return;
        }
    }
    if (!frames.empty()) {
        socket_.flush();
    }
    if (model_.active()) {
        if (!keepalive_.isActive()) {
            keepalive_.start();
        }
    } else {
        keepalive_.stop();
        noPhaseEnd_.stop();
        if (!model_.armed()) {
            inactivity_.stop();
        }
    }
}

void PtpRelay::noteInput() {
    if (model_.active() || model_.armed()) {
        inactivity_.start();
    }
}

void PtpRelay::finishPan() {
    noPhaseEnd_.stop();
    sendFrames(model_.onTouchpadScroll(0.0F, 0.0F, true, nowNs()));
}

void PtpRelay::cancel() {
    sendFrames(model_.onCancel(nowNs()));
    reset();
}

bool PtpRelay::wheel(QWheelEvent *event) {
    const auto *device = event->device();
    const bool isTouchpad = device && device->type() == QInputDevice::DeviceType::TouchPad;
    const bool ctrl = event->modifiers().testFlag(Qt::ControlModifier);
    if (logGestures_) {
        qInfo() << "[ptp] wheel" << event->pixelDelta() << event->angleDelta()
                << event->phase() << "inverted=" << event->inverted()
                << "device=" << (device ? device->name() : QStringLiteral("unknown"))
                << "type=" << (device ? device->type() : QInputDevice::DeviceType::Unknown)
                << "modifiers=" << event->modifiers()
                << "route=" << (isTouchpad && !ctrl ? "ptp" : "qemu-wheel")
                << "active=" << model_.active();
    }
    // Preserve conventional Ctrl+wheel zoom and release outstanding contacts
    // before forwarding a conventional wheel event to QEMU.
    if (!isTouchpad || ctrl) {
        if (model_.active() || model_.armed()) {
            cancel();
        }
        return false;
    }
    // Windows computes its own scroll inertia: never forward host momentum.
    if (event->phase() == Qt::ScrollMomentum) {
        finishPan();
        return true;
    }
    const auto pixels = event->pixelDelta();
    // Wayland normally supplies pixel deltas; angle-only devices use a coarse fallback.
    const auto delta = pixels.isNull() ? QPointF(event->angleDelta()) / 8.0 : QPointF(pixels);
    const bool end = event->phase() == Qt::ScrollEnd;
    sendFrames(model_.onTouchpadScroll(static_cast<float>(delta.x()),
                                      static_cast<float>(delta.y()), end, nowNs()));
    if (event->phase() == Qt::NoScrollPhase && model_.active()) {
        noPhaseEnd_.start();
    } else {
        noPhaseEnd_.stop();
    }
    noteInput();
    return true;
}

bool PtpRelay::nativeGesture(QNativeGestureEvent *event) {
    if (logGestures_) {
        qInfo() << "[ptp] native" << event->gestureType() << event->fingerCount()
                << event->value() << event->delta();
    }
    if (event->fingerCount() > 0 && event->fingerCount() != 2) {
        cancel();
        return false;
    }
    const auto now = nowNs();
    switch (event->gestureType()) {
    case Qt::BeginNativeGesture:
        noPhaseEnd_.stop();
        sendFrames(model_.onPinchBegin(now));
        break;
    case Qt::ZoomNativeGesture: {
        noPhaseEnd_.stop();
        const auto delta = event->delta();
        sendFrames(model_.onPinchUpdate(static_cast<float>(event->value()),
                                       static_cast<float>(delta.x()),
                                       static_cast<float>(delta.y()), now));
        break;
    }
    case Qt::RotateNativeGesture:
        // Orientation changes alone do not generate a zoom or tap.
        break;
    case Qt::EndNativeGesture:
        sendFrames(model_.onPinchEnd(now));
        break;
    default:
        return false;
    }
    noteInput();
    return true;
}

} // namespace vqt
