#include "display/frame_presenter.hpp"
#include "display/frame_overlay.hpp"
#include "display/frame_trace.hpp"

#include <QOpenGLWidget>
#include <QWindow>

#include <sys/timerfd.h>
#include <unistd.h>
#include <utility>

namespace vqt {

FramePresenter::FramePresenter(QOpenGLWidget &widget)
    : widget_(widget),
      feedback_(
          [this](Presentation result) {
              traceFrame(result.frame, result.discarded ? "discarded" : "presented", result.time,
                         result.refresh);
              if (!firstFrame_ || result.frame < firstFrame_) return;
              if (overlay_) overlay_->record(result);
              if (result.discarded) return;
              if (!result.time || !result.vsync)
                  clock_ = {};
              else
                  clock_.presented(result.time, result.refresh);
          },
          [this] {
              traceFrame(0, "ready");
              // Only cancel cluster-coalescing waits on frame-ready; phase waits
              // target an exact post-VBlank deadline and must not flush early into
              // the compositor's cutoff window.
              if (waitKind_ == WaitKind::Cluster && timerActive_) {
                  stopTimer();
                  waitKind_ = WaitKind::None;
                  if (pending_) requestPaint(g_get_monotonic_time());
              }
          }),
      pace_(qEnvironmentVariable("VQT_FRAME_PACING") != "0"),
      phasePace_(pace_ && qEnvironmentVariable("VQT_PHASE_PACING") != "0") {
    timerFd_.reset(::timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC));
    if (timerFd_) {
        timerNotifier_ = std::make_unique<QSocketNotifier>(timerFd_.get(), QSocketNotifier::Read);
        timerNotifier_->setEnabled(false);
        QObject::connect(timerNotifier_.get(), &QSocketNotifier::activated, &lifetime_, [this] {
            std::uint64_t expirations = 0;
            while (::read(timerFd_.get(), &expirations, sizeof(expirations)) > 0) {
            }
            if (!timerActive_) return;
            timerActive_ = false;
            timerNotifier_->setEnabled(false);
            waitKind_ = WaitKind::None;
            if (pending_) requestPaint(g_get_monotonic_time());
        });
    }
    QObject::connect(&widget_, &QOpenGLWidget::aboutToCompose, &lifetime_, [this] {
        if (!painted_) return;
        composing_           = std::exchange(painted_, 0);
        composingAt_         = std::exchange(paintedAt_, 0);
        const bool requested = feedback_.request(widget_.window()->windowHandle(), composing_);
        traceFrame(composing_, "compose", requested);
    });
    QObject::connect(&widget_, &QOpenGLWidget::frameSwapped, &lifetime_, [this] {
        if (!composing_) return;
        const auto frame = std::exchange(composing_, 0);
        const auto start = std::exchange(composingAt_, 0);
        const auto now   = g_get_monotonic_time();
        if (start > 0 && now > start) {
            clock_.swapped(now - start);
        }
        traceFrame(frame, "swapped");
    });
}

FramePresenter::~FramePresenter() {
    stopTimer();
    timerNotifier_.reset();
    timerFd_.reset();
}

void FramePresenter::toggleOverlay() {
    if (overlay_) {
        overlay_.reset();
        widget_.update();
        return;
    }
    overlay_ = std::make_unique<FrameOverlay>(widget_);
    widget_.update();
}

void FramePresenter::paintOverlay(QOpenGLFunctions &gl, FullscreenTextureRenderer &renderer,
                                  const QSize &viewportPx, double dpr) {
    if (overlay_) {
        overlay_->paint(gl, renderer, viewportPx, dpr);
    }
}

void FramePresenter::releaseGl(QOpenGLFunctions &gl) noexcept {
    if (overlay_) {
        overlay_->releaseGl(gl);
    }
}

void FramePresenter::discardGlHandle() noexcept {
    if (overlay_) {
        overlay_->discardGlHandle();
    }
}

void FramePresenter::captured(std::uint64_t id, bool partial) {
    const auto now = g_get_monotonic_time();
    if (!firstFrame_) firstFrame_ = id;
    const auto wait = pace_ ? clock_.wait(now, partial, phasePace_) : FrameWait{};
    // Captures have already accumulated damage in one owned texture. Replace
    // only the paint request, without extending the original deadline.
    if (auto old = std::exchange(pending_, id)) {
        traceFrame(old, "superseded", id);
        if (waitKind_ == WaitKind::Cluster && timerActive_) {
            stopTimer();
            waitKind_ = WaitKind::None;
            requestPaint(now);
        }
        return;
    }
    traceFrame(id, "schedule", wait.delayUs, static_cast<std::int64_t>(wait.kind));
    if (wait.delayUs > 0 && startTimer(wait.delayUs)) {
        waitKind_ = wait.kind;
        return;
    }
    waitKind_ = WaitKind::None;
    requestPaint(now);
}

void FramePresenter::painted() {
    if (!pending_) return;
    stopTimer();
    waitKind_ = WaitKind::None;
    if (painted_) traceFrame(painted_, "superseded", pending_);
    painted_   = std::exchange(pending_, 0);
    paintedAt_ = std::exchange(requestedAt_, 0);
    traceFrame(painted_, "paint");
}

void FramePresenter::reset() {
    if (overlay_) overlay_->reset();
    stopTimer();
    waitKind_ = WaitKind::None;
    pending_ = painted_ = composing_ = firstFrame_ = 0;
    requestedAt_ = paintedAt_ = composingAt_ = 0;
    clock_                                   = {};
}

void FramePresenter::requestPaint(std::int64_t now) {
    requestedAt_ = now;
    widget_.update();
}

bool FramePresenter::startTimer(std::int64_t delayUs) {
    if (!timerFd_ || !timerNotifier_ || delayUs <= 0) return false;
    itimerspec spec{};
    spec.it_value.tv_sec  = static_cast<time_t>(delayUs / 1000000);
    spec.it_value.tv_nsec = static_cast<long>((delayUs % 1000000) * 1000);
    if (::timerfd_settime(timerFd_.get(), 0, &spec, nullptr) != 0) {
        stopTimer();
        return false;
    }
    timerActive_ = true;
    timerNotifier_->setEnabled(true);
    return true;
}

void FramePresenter::stopTimer() {
    if (!timerActive_) return;
    timerActive_ = false;
    if (timerNotifier_) timerNotifier_->setEnabled(false);
    if (timerFd_) {
        itimerspec disarm{};
        ::timerfd_settime(timerFd_.get(), 0, &disarm, nullptr);
    }
}

} // namespace vqt
