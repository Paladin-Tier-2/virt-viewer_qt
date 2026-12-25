#include "input/ptp_input.hpp"
#include "display/frame_trace.hpp"

#include <QByteArray>
#include <QDebug>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QHostAddress>
#include <QInputDevice>
#include <QNativeGestureEvent>
#include <QSettings>
#include <QStandardPaths>
#include <QWheelEvent>
#include <QtGlobal>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <stdexcept>
#include <sys/timerfd.h>
#include <unistd.h>

namespace vqt {
namespace {
constexpr qint64 MaxQueuedBytes          = 64 * ptp::FrameSize;
constexpr int ConnectionTimeoutMs        = 1500;
constexpr int GeometryHandshakeTimeoutMs = 2000;
constexpr int GeometryHandshakeBytes     = 12;
constexpr int GeometryHeaderBytes        = 6;
constexpr unsigned MinPadDimensionMm     = 120;
constexpr unsigned MaxPadDimensionMm     = 1600;
constexpr unsigned MinPadResolution      = 1;
constexpr unsigned MaxPadResolution      = 100;
constexpr unsigned MaxLogicalCoordinate  = 32767;
constexpr int DefaultPtpPort             = 47293;
constexpr int MinPtpPort                 = 1024;
constexpr int MaxPtpPort                 = 65535;
constexpr float MinPanGain               = 0.02F;
constexpr float MaxPanGain               = 0.5F;
constexpr double AngleUnitsPerPixel      = 8.0;

// Timers for the legacy Qt gesture fallback, not the raw evdev path.
constexpr int LegacyKeepaliveMs         = 100;
constexpr int LegacyNoPhaseEndMs        = 160;
constexpr int LegacyInactivityTimeoutMs = 750;

// Keep QEMU's 400 ms usb-ptp watchdog alive during motionless raw-evdev holds.
constexpr int RawKeepaliveMs = 150;

// Stay faster than 240 Hz (4.167 ms) so resampled ticks never drift behind
// guest VSync, yet > 4.000 ms so legacy poll-interval-ms=4 VMs never back up.
constexpr std::uint64_t MinResamplePeriodNs = 4'050'000ULL;

ptp::ModelConfig modelConfig(bool invertScroll, const QSettings &settings) {
    ptp::ModelConfig config{};
    const auto value = qEnvironmentVariableIsSet("VQT_PTP_PAN_GAIN")
                           ? QString::fromUtf8(qgetenv("VQT_PTP_PAN_GAIN"))
                           : settings.value(QStringLiteral("pan/gain"), 0.16).toString();
    bool ok          = false;
    const float gain = value.toFloat(&ok);
    if (!ok || !std::isfinite(gain) || gain < MinPanGain || gain > MaxPanGain) {
        throw std::runtime_error("PTP pan gain must be a number in [0.02, 0.5] mm/px");
    }
    config.panGainMmPerPx = gain;
    const auto inverted =
        settings.value(QStringLiteral("pan/invert_scroll"), false).toString().toLower();
    if (inverted != QStringLiteral("true") && inverted != QStringLiteral("false")) {
        throw std::runtime_error("PTP invert_scroll must be true or false");
    }
    config.invertScroll = invertScroll || inverted == QStringLiteral("true");
    return config;
}

unsigned readU16(const QByteArray &data, int offset) {
    return static_cast<unsigned char>(data[offset]) |
           (static_cast<unsigned char>(data[offset + 1]) << 8);
}

void readNativeGeometry(QIODevice &transport, ptp::ModelConfig &config) {
    QByteArray hello;
    QElapsedTimer timer;
    timer.start();
    while (hello.size() < GeometryHandshakeBytes) {
        hello += transport.read(GeometryHandshakeBytes - hello.size());
        if (hello.size() == GeometryHandshakeBytes) {
            break;
        }
        const auto remaining = GeometryHandshakeTimeoutMs - timer.elapsed();
        if (remaining <= 0 || !transport.waitForReadyRead(static_cast<int>(remaining))) {
            throw std::runtime_error("Native QEMU PTP configuration handshake timed out");
        }
    }
    if (hello.left(GeometryHeaderBytes) != QByteArray("PTPC\1\0", GeometryHeaderBytes)) {
        throw std::runtime_error("Invalid native QEMU PTP configuration handshake");
    }
    const unsigned w = readU16(hello, 6), h = readU16(hello, 8), r = readU16(hello, 10);
    if (w < MinPadDimensionMm || w > MaxPadDimensionMm || h < MinPadDimensionMm ||
        h > MaxPadDimensionMm || r < MinPadResolution || r > MaxPadResolution ||
        w * r > MaxLogicalCoordinate || h * r > MaxLogicalCoordinate) {
        throw std::runtime_error("Invalid native QEMU PTP geometry");
    }
    config.widthMm  = static_cast<float>(w);
    config.heightMm = static_cast<float>(h);
    config.maxX     = static_cast<std::uint16_t>(w * r);
    config.maxY     = static_cast<std::uint16_t>(h * r);
}
} // namespace

PtpInput::PtpInput(bool invertScroll, bool logGestures, const QString &configPath)
    : logGestures_(logGestures) {
    const auto path = configPath.isEmpty()
                          ? QStandardPaths::writableLocation(QStandardPaths::ConfigLocation) +
                                QStringLiteral("/virt-viewer-qt/touchpad.ini")
                          : configPath;
    if (!configPath.isEmpty() && !QFileInfo::exists(path)) {
        throw std::runtime_error("PTP config file not found: " + path.toStdString());
    }
    const QSettings settings(path, QSettings::IniFormat);
    auto config           = modelConfig(invertScroll, settings);
    const auto nativePath = settings.value(QStringLiteral("native/socket")).toString();
    tcp_                  = nativePath.isEmpty();

    const auto disconnected = [this] {
        reset();
        qWarning() << "PTP transport disconnected; restart the viewer to reconnect";
    };
    if (tcp_) {
        bool ok        = false;
        const int port = settings.value(QStringLiteral("native/port"), DefaultPtpPort).toInt(&ok);
        if (!ok || port < MinPtpPort || port > MaxPtpPort) {
            throw std::runtime_error("Invalid native PTP port");
        }
        nativeSocket_.connectToHost(QHostAddress::LocalHost, static_cast<quint16>(port));
        if (!nativeSocket_.waitForConnected(ConnectionTimeoutMs)) {
            throw std::runtime_error("Native QEMU PTP connection failed: " +
                                     nativeSocket_.errorString().toStdString());
        }
        nativeSocket_.setSocketOption(QAbstractSocket::LowDelayOption, 1);
        transport_ = &nativeSocket_;
        connect(&nativeSocket_, &QTcpSocket::disconnected, this, disconnected);
    } else {
        socket_.connectToServer(nativePath);
        if (!socket_.waitForConnected(ConnectionTimeoutMs)) {
            throw std::runtime_error("Native QEMU PTP socket failed: " +
                                     socket_.errorString().toStdString());
        }
        transport_ = &socket_;
        connect(&socket_, &QLocalSocket::disconnected, this, disconnected);
    }

    readNativeGeometry(*transport_, config);
    if (traceToStderr()) {
        connect(transport_, &QIODevice::bytesWritten, this, [this](qint64 bytes) {
            traceFrame(0, "written", bytes, transport_->bytesToWrite());
        });
    }
    if (settings.status() != QSettings::NoError) {
        throw std::runtime_error("Unable to read PTP configuration");
    }

    model_ = ptp::PtpContactModel(config);
    qInfo() << "PTP geometry:" << config.widthMm << "x" << config.heightMm << "mm, logical maxima"
            << config.maxX << config.maxY;

    keepalive_.setInterval(LegacyKeepaliveMs);
    keepalive_.setTimerType(Qt::PreciseTimer);
    connect(&keepalive_, &QTimer::timeout, this,
            [this] { sendFrames(model_.onKeepalive(nowNs()), FrameSource::Keepalive); });
    noPhaseEnd_.setSingleShot(true);
    noPhaseEnd_.setInterval(LegacyNoPhaseEndMs);
    connect(&noPhaseEnd_, &QTimer::timeout, this, [this] { finishPan(); });
    // Avoid indefinitely holding virtual contacts when a compositor loses End.
    inactivity_.setSingleShot(true);
    inactivity_.setInterval(LegacyInactivityTimeoutMs);
    connect(&inactivity_, &QTimer::timeout, this, [this] { cancel(); });

    rawKeepalive_.setSingleShot(true);
    rawKeepalive_.setTimerType(Qt::PreciseTimer);
    connect(&rawKeepalive_, &QTimer::timeout, this, [this] {
        if (rawModel_) {
            sendFrames(rawModel_->onKeepalive(nowNs()), FrameSource::Keepalive);
        }
    });
    resampleDisabled_ =
        QString::fromUtf8(qgetenv("VQT_PTP_RESAMPLE")).trimmed() == QStringLiteral("0");
    if (!resampleDisabled_) {
        resampleFd_.reset(::timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC));
        if (resampleFd_) {
            resampleNotifier_ = new QSocketNotifier(resampleFd_.get(), QSocketNotifier::Read, this);
            resampleNotifier_->setEnabled(false);
            connect(resampleNotifier_, &QSocketNotifier::activated, this,
                    [this] { onResampleTick(); });
        }
    }
    initRawTouchpad(config);
    qInfo() << "Native QEMU PTP connected; pan gain=" << model_.config().panGainMmPerPx << "mm/px";
}

void PtpInput::initRawTouchpad(const ptp::ModelConfig &config) {
    const QString evdevEnv = QString::fromUtf8(qgetenv("VQT_PTP_EVDEV")).trimmed();
    if (evdevEnv == QStringLiteral("0")) {
        return;
    }
    ptp::RawPadGeometry target{};
    target.ptpWidthMm    = config.widthMm;
    target.ptpHeightMm   = config.heightMm;
    target.ptpMaxX       = config.maxX;
    target.ptpMaxY       = config.maxY;
    target.tapSuppressMm = config.panTapSuppressMm;
    target.invertScroll  = config.invertScroll;
    rawTouchpad_         = EvdevTouchpad::open(target, evdevEnv, this);
    if (!rawTouchpad_) {
        if (!evdevEnv.isEmpty()) {
            qWarning() << "VQT_PTP_EVDEV device unavailable:" << evdevEnv;
        }
        return;
    }
    const auto &info = rawTouchpad_->info();
    rawModel_.emplace(info.geometry);
    rawModel_->setOutputPeriodNs(resamplePeriodNs_);
    rawTouchpad_->setSyncHandler([this](const ptp::RawSlotSnapshot &slots) { onRawSync(slots); });
    rawTouchpad_->setErrorHandler([this] {
        qWarning() << "Raw evdev touchpad unavailable; falling back to Wayland scroll events";
        if (rawModel_) {
            sendFrames(rawModel_->onCancel(nowNs()), FrameSource::Evdev);
            rawModel_.reset();
        }
        rawKeepalive_.stop();
        updateResampleTimer();
        rawTouchpad_.release()->deleteLater();
    });
    const double wMm =
        info.geometry.resX > 0
            ? static_cast<double>(info.geometry.maxX - info.geometry.minX) / info.geometry.resX
            : 0.0;
    const double hMm =
        info.geometry.resY > 0
            ? static_cast<double>(info.geometry.maxY - info.geometry.minY) / info.geometry.resY
            : 0.0;
    qInfo() << "Raw evdev PTP enabled:" << info.devicePath << info.deviceName << "(" << wMm << "x"
            << hMm << "mm)";
}

void PtpInput::onRawSync(const ptp::RawSlotSnapshot &slots) {
    if (!rawModel_) {
        return;
    }
    if (rawTargetActive_) traceFrame(0, "evdev-sync");
    const auto frames = rawModel_->onSync(slots, rawTargetActive_, nowNs());
    if (!frames.empty()) {
        sendFrames(frames, FrameSource::Evdev);
    }
    updateResampleTimer();
}

void PtpInput::onResampleTick() {
    std::uint64_t expirations = 0;
    while (::read(resampleFd_.get(), &expirations, sizeof(expirations)) > 0) {
    }
    if (!rawModel_) {
        updateResampleTimer();
        return;
    }
    const auto frames = rawModel_->onTick(nowNs());
    if (!frames.empty()) {
        sendFrames(frames, FrameSource::Resample);
    }
    updateResampleTimer();
}

void PtpInput::updateResampleTimer() {
    if (!resampleFd_ || !resampleNotifier_) {
        return;
    }
    const bool want = rawModel_ && rawModel_->needsResampleTick() && resamplePeriodNs_ > 0;
    if (want == resampleArmed_ && (!want || armedPeriodNs_ == resamplePeriodNs_)) {
        return;
    }
    itimerspec spec{};
    if (want) {
        spec.it_value.tv_sec  = static_cast<time_t>(resamplePeriodNs_ / 1'000'000'000ULL);
        spec.it_value.tv_nsec = static_cast<long>(resamplePeriodNs_ % 1'000'000'000ULL);
        spec.it_interval      = spec.it_value;
        armedPeriodNs_        = resamplePeriodNs_;
    } else {
        armedPeriodNs_ = 0;
    }
    if (::timerfd_settime(resampleFd_.get(), 0, &spec, nullptr) == 0) {
        resampleArmed_ = want;
        resampleNotifier_->setEnabled(want);
    } else {
        resampleArmed_ = false;
        armedPeriodNs_ = 0;
        resampleNotifier_->setEnabled(false);
    }
}

void PtpInput::setRefreshMilliHz(std::uint32_t refreshMilliHz) {
    if (resampleDisabled_ || refreshMilliHz == 0) {
        resamplePeriodNs_ = 0;
    } else {
        const std::uint64_t frameNs = 1'000'000'000'000ULL / refreshMilliHz;
        resamplePeriodNs_ = std::max<std::uint64_t>(MinResamplePeriodNs, frameNs * 98 / 100);
    }
    if (rawModel_) {
        rawModel_->setOutputPeriodNs(resamplePeriodNs_);
    }
    updateResampleTimer();
}

PtpInput::~PtpInput() {
    if (resampleNotifier_) {
        resampleNotifier_->setEnabled(false);
    }
    resampleFd_.reset();
    QObject::disconnect(&socket_, nullptr, this, nullptr);
    QObject::disconnect(&nativeSocket_, nullptr, this, nullptr);
}

std::uint64_t PtpInput::nowNs() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch())
                                          .count());
}

void PtpInput::reset() {
    model_.onCancel(nowNs());
    if (rawModel_) {
        rawModel_->onCancel(nowNs());
    }
    keepalive_.stop();
    rawKeepalive_.stop();
    noPhaseEnd_.stop();
    inactivity_.stop();
    updateResampleTimer();
}

void PtpInput::setRawTargetActive(bool active) {
    rawTargetActive_ = active;
    if (!active && rawModel_ && rawModel_->active()) {
        sendFrames(rawModel_->onCancel(nowNs()), FrameSource::Evdev);
        rawKeepalive_.stop();
    }
    updateResampleTimer();
}

void PtpInput::sendFrames(const std::vector<ptp::Frame> &frames, FrameSource source) {
    if (!transport_ || (tcp_ ? nativeSocket_.state() != QAbstractSocket::ConnectedState
                             : socket_.state() != QLocalSocket::ConnectedState)) {
        reset();
        return;
    }
    const char *srcName = source == FrameSource::Evdev       ? "evdev"
                          : source == FrameSource::Resample  ? "resample"
                          : source == FrameSource::Keepalive ? "keepalive"
                                                             : "wayland";
    for (const auto &frame : frames) {
        if (logGestures_ && frame.contactCount == 2) {
            const auto &a                = frame.contacts[0];
            const auto &b                = frame.contacts[1];
            const auto &cfg              = model_.config();
            const auto marginX           = std::lround(cfg.marginMm * cfg.maxX / cfg.widthMm);
            const auto marginY           = std::lround(cfg.marginMm * cfg.maxY / cfg.heightMm);
            const bool atHorizontalLimit = a.x == marginX || b.x == cfg.maxX - marginX;
            const bool atVerticalLimit   = a.y == marginY || a.y == cfg.maxY - marginY;
            qInfo() << "[ptp] HID" << "src=" << srcName << "ids=" << int(a.id) << int(b.id)
                    << "tip=" << a.tipSwitch << b.tipSwitch << "confidence=" << a.confidence
                    << b.confidence << "xy=" << a.x << a.y << b.x << b.y
                    << "x-limit=" << atHorizontalLimit << "y-limit=" << atVerticalLimit;
        }
        const auto encoded = ptp::encodeFrame(frame, model_.config().maxX, model_.config().maxY);
        const auto *bytes  = std::get_if<ptp::WireBytes>(&encoded);
        if (!bytes ||
            transport_->bytesToWrite() + static_cast<qint64>(ptp::FrameSize) > MaxQueuedBytes ||
            transport_->write(reinterpret_cast<const char *>(bytes->data()),
                              static_cast<qint64>(bytes->size())) !=
                static_cast<qint64>(bytes->size())) {
            qWarning() << "PTP transport rejected frame or exceeded queue limit";
            if (tcp_) {
                nativeSocket_.abort();
            } else {
                socket_.abort();
            }
            reset();
            return;
        }
        if (traceFrames()) {
            const auto &contact = frame.contacts[0];
            const char *kind    = source == FrameSource::Keepalive ? "keepalive"
                                  : contact.tipSwitch              ? "contact"
                                                                   : "lift";
            if (frameEvents.enabled())
                traceFrame(0, kind);
            else
                traceFrame(0, kind, contact.x, contact.y);
        }
    }
    if (!frames.empty()) {
        if (tcp_) {
            nativeSocket_.flush();
        } else {
            socket_.flush();
        }
    }
    if (rawModel_) {
        if (rawModel_->active()) {
            rawKeepalive_.start(RawKeepaliveMs);
        } else {
            rawKeepalive_.stop();
        }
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

void PtpInput::noteInput() {
    if (model_.active() || model_.armed()) {
        inactivity_.start();
    }
}

void PtpInput::finishPan() {
    noPhaseEnd_.stop();
    sendFrames(model_.onTouchpadScroll(0.0F, 0.0F, true, nowNs()), FrameSource::Wayland);
}

void PtpInput::cancel() {
    if (rawModel_ && rawModel_->active()) {
        sendFrames(rawModel_->onCancel(nowNs()), FrameSource::Evdev);
    }
    sendFrames(model_.onCancel(nowNs()), FrameSource::Wayland);
    reset();
}

bool PtpInput::wheel(QWheelEvent *event) {
    const auto *device    = event->device();
    const bool isTouchpad = device && device->type() == QInputDevice::DeviceType::TouchPad;
    const bool ctrl       = event->modifiers().testFlag(Qt::ControlModifier);
    if (hasRawTouchpad()) {
        if (!isTouchpad) {
            return false;
        }
        if (logGestures_) {
            qInfo() << "[ptp] wheel" << event->pixelDelta() << event->angleDelta() << event->phase()
                    << "route= evdev-swallow";
        }
        return true;
    }
    if (logGestures_) {
        qInfo() << "[ptp] wheel" << event->pixelDelta() << event->angleDelta() << event->phase()
                << "inverted=" << event->inverted()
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
    const auto delta =
        pixels.isNull() ? QPointF(event->angleDelta()) / AngleUnitsPerPixel : QPointF(pixels);
    const bool end = event->phase() == Qt::ScrollEnd;
    sendFrames(model_.onTouchpadScroll(static_cast<float>(delta.x()), static_cast<float>(delta.y()),
                                       end, nowNs()),
               FrameSource::Wayland);
    if (event->phase() == Qt::NoScrollPhase && model_.active()) {
        noPhaseEnd_.start();
    } else {
        noPhaseEnd_.stop();
    }
    noteInput();
    return true;
}

bool PtpInput::nativeGesture(QNativeGestureEvent *event) {
    if (hasRawTouchpad()) {
        if (logGestures_) {
            qInfo() << "[ptp] native" << event->gestureType() << "route= evdev-swallow";
        }
        return true;
    }
    if (logGestures_) {
        qInfo() << "[ptp] native" << event->gestureType() << event->fingerCount() << event->value()
                << event->delta();
    }
    if (event->fingerCount() > 0 && event->fingerCount() != 2) {
        cancel();
        return false;
    }
    const auto now = nowNs();
    switch (event->gestureType()) {
    case Qt::BeginNativeGesture:
        noPhaseEnd_.stop();
        sendFrames(model_.onPinchBegin(now), FrameSource::Wayland);
        break;
    case Qt::ZoomNativeGesture: {
        noPhaseEnd_.stop();
        const auto delta = event->delta();
        sendFrames(model_.onPinchUpdate(static_cast<float>(event->value()),
                                        static_cast<float>(delta.x()),
                                        static_cast<float>(delta.y()), now),
                   FrameSource::Wayland);
        break;
    }
    case Qt::RotateNativeGesture:
        // Orientation changes alone do not generate a zoom or tap.
        break;
    case Qt::EndNativeGesture:
        sendFrames(model_.onPinchEnd(now), FrameSource::Wayland);
        break;
    default:
        return false;
    }
    noteInput();
    return true;
}

} // namespace vqt
