#include "display/display_widget.hpp"
#include "display/frame_trace.hpp"
#include "input/mouse_wheel.hpp"
#include "input/ptp_input.hpp"
#include "input/wheel_route.hpp"

#include <QEnterEvent>
#include <QEvent>
#include <QFocusEvent>
#include <QGuiApplication>
#include <QHideEvent>
#include <QInputDevice>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QNativeGestureEvent>
#include <QWheelEvent>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>

namespace vqt {

namespace {

std::uint64_t steadyNowNs() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch())
                                          .count());
}

std::uint32_t clampCoordinate(double coordinate, int widgetExtent, std::uint32_t guestExtent) {
    if (widgetExtent <= 0 || guestExtent == 0) {
        return 0;
    }
    const long rounded = std::lround(coordinate * static_cast<double>(guestExtent) /
                                     static_cast<double>(widgetExtent));
    return static_cast<std::uint32_t>(std::clamp(rounded, 0L, static_cast<long>(guestExtent - 1)));
}

} // namespace

void DisplayWidget::keyPressEvent(QKeyEvent *event) {
    if (event->key() == Qt::Key_F10 && event->modifiers() == Qt::NoModifier) {
        if (!event->isAutoRepeat()) {
            if (!presenter_.overlayVisible() && glReady_ && dmaBufSnapshot_.inWidget()) {
                makeCurrent();
                if (QOpenGLContext::currentContext() == context() &&
                    !dmaBufSnapshot_.preserveWidget(*gl_)) {
                    dmaBufSnapshot_.reset();
                }
                doneCurrent();
            }
            presenter_.toggleOverlay();
        }
        event->accept();
        return;
    }
    const bool fullscreenShortcut =
        event->key() == Qt::Key_F11 ||
        (event->key() == Qt::Key_F && event->modifiers().testFlag(Qt::ControlModifier) &&
         event->modifiers().testFlag(Qt::AltModifier));
    if (fullscreenShortcut) {
        if (!event->isAutoRepeat() && fullscreenToggleHandler_) {
            fullscreenToggleHandler_();
        }
        event->accept();
        return;
    }
    if (event->nativeScanCode() >= 8) {
        const auto qnumber = pressedKeys_.press(event->nativeScanCode() - 8);
        if (qnumber && qemuClient_ != nullptr) {
            qemuClient_->sendKey(*qnumber, true);
        }
    }
    event->accept();
}

void DisplayWidget::keyReleaseEvent(QKeyEvent *event) {
    if (!event->isAutoRepeat() && event->nativeScanCode() >= 8) {
        const auto qnumber = pressedKeys_.release(event->nativeScanCode() - 8);
        if (qnumber && qemuClient_ != nullptr) {
            qemuClient_->sendKey(*qnumber, false);
        }
    }
    event->accept();
}

void DisplayWidget::setPtpInput(PtpInput *input) {
    ptpInput_ = input;
    if (ptpInput_ && lastRefreshMilliHz_ != 0) {
        ptpInput_->setRefreshMilliHz(lastRefreshMilliHz_);
    }
    updatePtpTarget();
}

void DisplayWidget::updatePtpTarget() {
    if (ptpInput_) {
        ptpInput_->setRawTargetActive(isVisible() && pointerInside_);
    }
}

void DisplayWidget::setPointerRefreshMilliHz(std::uint32_t refreshMilliHz) {
    const std::uint64_t periodNs =
        pointerResampleDisabled_ ? 0 : resamplePeriodForRefreshMilliHz(refreshMilliHz);
    pointerResampler_.setOutputPeriodNs(periodNs);
    pointerResampleTimer_.setRunning(pointerResampler_.needsTick(), periodNs);
}

void DisplayWidget::onPointerResampleTick() {
    if (const auto pos = pointerResampler_.onTick(steadyNowNs())) {
        sendPointerPosition(QPointF(pos->x, pos->y));
    }
    pointerResampleTimer_.setRunning(pointerResampler_.needsTick(),
                                     pointerResampler_.outputPeriodNs());
}

void DisplayWidget::resetPointerResampler() {
    pointerResampler_.reset();
    pointerResampleTimer_.stop();
}

void DisplayWidget::mouseMoveEvent(QMouseEvent *event) {
    if (event->buttons() != Qt::NoButton) traceFrame(0, "drag", event->timestamp());
    pointerInside_ = true;
    updatePtpTarget();
    const auto pos = event->position();
    if (const auto emitted = pointerResampler_.onMove(pos.x(), pos.y(), steadyNowNs())) {
        sendPointerPosition(QPointF(emitted->x, emitted->y));
    }
    pointerResampleTimer_.setRunning(pointerResampler_.needsTick(),
                                     pointerResampler_.outputPeriodNs());
    event->accept();
}

void DisplayWidget::mousePressEvent(QMouseEvent *event) {
    setFocus(Qt::MouseFocusReason);
    pointerInside_ = true;
    updatePtpTarget();
    const auto pos = event->position();
    pointerResampler_.snap(pos.x(), pos.y(), steadyNowNs());
    pointerResampleTimer_.stop();
    sendPointerPosition(pos);
    std::uint32_t button = 0;
    switch (event->button()) {
    case Qt::LeftButton:
        button = 0;
        break;
    case Qt::MiddleButton:
        button = 1;
        break;
    case Qt::RightButton:
        button = 2;
        break;
    case Qt::BackButton:
        button = 5;
        break;
    case Qt::ForwardButton:
        button = 6;
        break;
    default:
        event->ignore();
        return;
    }
    const std::uint32_t mask = 1U << button;
    if ((pressedMouseButtons_ & mask) == 0U) {
        pressedMouseButtons_ |= mask;
        if (qemuClient_ != nullptr) {
            qemuClient_->sendMouseButton(button, true);
        }
    }
    event->accept();
}

void DisplayWidget::mouseReleaseEvent(QMouseEvent *event) {
    if (pointerResampler_.needsTick()) {
        const auto pos = event->position();
        pointerResampler_.snap(pos.x(), pos.y(), steadyNowNs());
        pointerResampleTimer_.stop();
        sendPointerPosition(pos);
    }
    std::uint32_t button = 0;
    switch (event->button()) {
    case Qt::LeftButton:
        button = 0;
        break;
    case Qt::MiddleButton:
        button = 1;
        break;
    case Qt::RightButton:
        button = 2;
        break;
    case Qt::BackButton:
        button = 5;
        break;
    case Qt::ForwardButton:
        button = 6;
        break;
    default:
        event->ignore();
        return;
    }
    const std::uint32_t mask = 1U << button;
    if ((pressedMouseButtons_ & mask) != 0U) {
        pressedMouseButtons_ &= ~mask;
        if (qemuClient_ != nullptr) {
            qemuClient_->sendMouseButton(button, false);
        }
    }
    event->accept();
}

void DisplayWidget::wheelEvent(QWheelEvent *event) {
    pointerInside_ = true;
    updatePtpTarget();
    if (pointerResampler_.needsTick()) {
        const auto pos = event->position();
        pointerResampler_.snap(pos.x(), pos.y(), steadyNowNs());
        pointerResampleTimer_.stop();
        sendPointerPosition(pos);
    }
    if (traceFrames()) {
        const auto delta = event->pixelDelta().isNull() ? event->angleDelta() : event->pixelDelta();
        traceFrame(0, "wheel", event->timestamp(), delta.y() ? delta.y() : delta.x());
    }
    static const bool wayland =
        QGuiApplication::platformName().startsWith(QStringLiteral("wayland"));
    const bool physicalWheel = waylandWheel(*event, wayland);
    if (physicalWheel && ptpInput_) {
        // The shared Wayland seat can still have contacts from a previous gesture.
        ptpInput_->cancel();
    } else if (ptpInput_ && ptpInput_->wheel(event)) {
        event->accept();
        return;
    }
    const QInputDevice *device = event->device();
    const bool isTouchpad =
        !physicalWheel && device != nullptr && device->type() == QInputDevice::DeviceType::TouchPad;
    QPoint delta = event->angleDelta();
    if (isTouchpad) {
        // Convert fractional wheel angles into conventional 120-unit detents.
        touchpadWheelRemainder_ += delta;
        delta = QPoint(touchpadWheelRemainder_.x() / WheelUnitsPerDetent,
                       touchpadWheelRemainder_.y() / WheelUnitsPerDetent);
        touchpadWheelRemainder_ -= delta * WheelUnitsPerDetent;
        for (int y = delta.y(); y != 0; y += y > 0 ? -1 : 1) {
            sendWheelButton(y > 0 ? 3 : 4);
        }
        for (int x = delta.x(); x != 0; x += x > 0 ? -1 : 1) {
            sendWheelButton(x < 0 ? 7 : 8);
        }
        event->accept();
        return;
    }
    if (qemuClient_) {
        static const bool trace = qEnvironmentVariableIsSet("VQT_WHEEL_TRACE");
        if (trace) {
            std::fprintf(stderr, "wheel %" G_GINT64_FORMAT " %llu %d %d %s\n",
                         g_get_monotonic_time(),
                         static_cast<unsigned long long>(event->timestamp()), delta.x(), delta.y(),
                         qemuClient_->supportsScroll() ? "scroll" : "buttons");
        }
        qemuClient_->sendMouseWheel(delta.x(), delta.y(), mouseScrollGain_);
    }
    event->accept();
}

void DisplayWidget::focusOutEvent(QFocusEvent *event) {
    resetPointerResampler();
    if (ptpInput_ && (!ptpInput_->hasRawTouchpad() || !pointerInside_)) {
        ptpInput_->cancel();
    }
    if (qemuClient_ != nullptr) {
        for (const QNumber qnumber : pressedKeys_.releaseAll()) {
            qemuClient_->sendKey(qnumber, false);
        }
        for (std::uint32_t button = 0; pressedMouseButtons_ != 0U; ++button) {
            const std::uint32_t mask = 1U << button;
            if ((pressedMouseButtons_ & mask) != 0U) {
                pressedMouseButtons_ &= ~mask;
                qemuClient_->sendMouseButton(button, false);
            }
        }
    } else {
        pressedKeys_.releaseAll();
        pressedMouseButtons_ = 0U;
    }
    QOpenGLWidget::focusOutEvent(event);
}

void DisplayWidget::enterEvent(QEnterEvent *event) {
    pointerInside_ = true;
    updatePtpTarget();
    QOpenGLWidget::enterEvent(event);
}

void DisplayWidget::leaveEvent(QEvent *event) {
    pointerInside_ = false;
    resetPointerResampler();
    if (ptpInput_) {
        ptpInput_->setRawTargetActive(false);
        ptpInput_->cancel();
    }
    QOpenGLWidget::leaveEvent(event);
}

void DisplayWidget::hideEvent(QHideEvent *event) {
    pointerInside_ = false;
    resetPointerResampler();
    if (ptpInput_) {
        ptpInput_->setRawTargetActive(false);
        ptpInput_->cancel();
    }
    QOpenGLWidget::hideEvent(event);
}

bool DisplayWidget::event(QEvent *event) {
    if (event->type() == QEvent::ScreenChangeInternal) scheduleResize();
    if (event->type() == QEvent::NativeGesture && ptpInput_ &&
        ptpInput_->nativeGesture(static_cast<QNativeGestureEvent *>(event))) {
        event->accept();
        return true;
    }
    if (event->type() == QEvent::NativeGesture) {
        event->accept();
        return true;
    }
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
    if (event->type() == QEvent::DevicePixelRatioChange) {
        scheduleResize();
    }
#endif
    return QOpenGLWidget::event(event);
}

void DisplayWidget::sendPointerPosition(const QPointF &position) {
    if (qemuClient_ == nullptr) {
        return;
    }
    const std::uint32_t width =
        guestWidth_ == 0 ? static_cast<std::uint32_t>(std::max(
                               1, static_cast<int>(std::lround(static_cast<double>(this->width()) *
                                                               devicePixelRatioF()))))
                         : guestWidth_;
    const std::uint32_t height =
        guestHeight_ == 0
            ? static_cast<std::uint32_t>(
                  std::max(1, static_cast<int>(std::lround(static_cast<double>(this->height()) *
                                                           devicePixelRatioF()))))
            : guestHeight_;
    qemuClient_->sendMouseAbsolute(clampCoordinate(position.x(), this->width(), width),
                                   clampCoordinate(position.y(), this->height(), height));
}

void DisplayWidget::sendWheelButton(std::uint32_t button) {
    traceFrame(0, "button", button);
    if (qemuClient_ != nullptr) {
        qemuClient_->sendMouseButton(button, true);
        qemuClient_->sendMouseButton(button, false);
    }
}

} // namespace vqt
