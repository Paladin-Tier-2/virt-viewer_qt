#include "display/frame_presenter.hpp"
#include "display/frame_overlay.hpp"
#include "display/frame_trace.hpp"

#include <QOpenGLWidget>
#include <QWindow>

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
              if (timer_.isActive()) {
                  timer_.stop();
                  widget_.update();
              }
          }),
      pace_(qEnvironmentVariable("VQT_FRAME_PACING") != "0") {
    timer_.setSingleShot(true);
    timer_.setTimerType(Qt::PreciseTimer);
    QObject::connect(&timer_, &QTimer::timeout, &timer_, [this] {
        if (pending_) widget_.update();
    });
    QObject::connect(&widget_, &QOpenGLWidget::aboutToCompose, &timer_, [this] {
        if (!painted_) return;
        composing_           = std::exchange(painted_, 0);
        const bool requested = feedback_.request(widget_.window()->windowHandle(), composing_);
        traceFrame(composing_, "compose", requested);
    });
    QObject::connect(&widget_, &QOpenGLWidget::frameSwapped, &timer_, [this] {
        if (!composing_) return;
        traceFrame(std::exchange(composing_, 0), "swapped");
    });
}

FramePresenter::~FramePresenter() = default;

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
    const int delay = pace_ ? clock_.waitMs(now, partial) : 0;
    // Captures have already accumulated damage in one owned texture. Replace
    // only the paint request, without extending the original deadline.
    if (auto old = std::exchange(pending_, id)) {
        traceFrame(old, "superseded", id);
        if (timer_.isActive()) {
            timer_.stop();
            widget_.update();
        }
        return;
    }
    traceFrame(id, "schedule", delay);
    if (delay)
        timer_.start(delay);
    else
        widget_.update();
}

void FramePresenter::painted() {
    if (!pending_) return;
    timer_.stop();
    if (painted_) traceFrame(painted_, "superseded", pending_);
    painted_ = std::exchange(pending_, 0);
    traceFrame(painted_, "paint");
}

void FramePresenter::reset() {
    if (overlay_) overlay_->reset();
    timer_.stop();
    pending_ = painted_ = composing_ = firstFrame_ = 0;
    clock_                                         = {};
}

} // namespace vqt
