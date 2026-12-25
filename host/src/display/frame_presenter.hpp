#pragma once

#include "display/frame_clock.hpp"
#include "display/presentation_feedback.hpp"
#include "unique_fd.hpp"

#include <QObject>
#include <QOpenGLFunctions>
#include <QSize>
#include <QSocketNotifier>
#include <cstdint>
#include <memory>

class QOpenGLWidget;

namespace vqt {

class FrameOverlay;
class FullscreenTextureRenderer;

class FramePresenter {
  public:
    explicit FramePresenter(QOpenGLWidget &widget);
    ~FramePresenter();
    void toggleOverlay();

    bool overlayVisible() const noexcept { return overlay_ != nullptr; }

    void paintOverlay(QOpenGLFunctions &gl, FullscreenTextureRenderer &renderer,
                      const QSize &viewportPx, double dpr);
    void releaseGl(QOpenGLFunctions &gl) noexcept;
    void discardGlHandle() noexcept;
    void captured(std::uint64_t id, bool partial);
    void painted();
    void reset();

  private:
    void requestPaint(std::int64_t now);
    bool startTimer(std::int64_t delayUs);
    void stopTimer();

    QOpenGLWidget &widget_;
    UniqueFd timerFd_;
    std::unique_ptr<QSocketNotifier> timerNotifier_;
    FrameClock clock_;
    std::unique_ptr<FrameOverlay> overlay_;
    PresentationFeedback feedback_;
    std::uint64_t pending_    = 0;
    std::uint64_t painted_    = 0;
    std::uint64_t composing_  = 0;
    std::uint64_t firstFrame_ = 0;
    std::int64_t requestedAt_ = 0;
    std::int64_t paintedAt_   = 0;
    std::int64_t composingAt_ = 0;
    WaitKind waitKind_        = WaitKind::None;
    bool timerActive_         = false;
    bool pace_;
    bool phasePace_;
    QObject lifetime_;
};

} // namespace vqt
