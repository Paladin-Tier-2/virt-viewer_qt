#pragma once

#include "display/frame_clock.hpp"
#include "display/presentation_feedback.hpp"

#include <QTimer>
#include <memory>

class QOpenGLWidget;

namespace vqt {

class FrameOverlay;

class FramePresenter {
  public:
    explicit FramePresenter(QOpenGLWidget &widget);
    ~FramePresenter();
    void toggleOverlay();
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
