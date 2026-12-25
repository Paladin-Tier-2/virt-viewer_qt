#pragma once

#include "display/frame_clock.hpp"
#include "display/presentation_feedback.hpp"

#include <QOpenGLFunctions>
#include <QSize>
#include <QTimer>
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
    QOpenGLWidget &widget_;
    QTimer timer_;
    FrameClock clock_;
    std::unique_ptr<FrameOverlay> overlay_;
    PresentationFeedback feedback_;
    std::uint64_t pending_    = 0;
    std::uint64_t painted_    = 0;
    std::uint64_t composing_  = 0;
    std::uint64_t firstFrame_ = 0;
    bool pace_;
};

} // namespace vqt
