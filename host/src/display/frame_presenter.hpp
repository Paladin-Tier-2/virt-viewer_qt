#pragma once

#include "display/frame_clock.hpp"
#include "display/presentation_feedback.hpp"

#include <QTimer>

class QOpenGLWidget;

namespace vqt {

class FramePresenter {
  public:
    explicit FramePresenter(QOpenGLWidget &widget);
    void captured(std::uint64_t id, bool partial);
    void painted();
    void reset();

  private:
    QOpenGLWidget &widget_;
    QTimer timer_;
    FrameClock clock_;
    PresentationFeedback feedback_;
    std::uint64_t pending_    = 0;
    std::uint64_t painted_    = 0;
    std::uint64_t composing_  = 0;
    std::uint64_t firstFrame_ = 0;
    bool pace_;
};

} // namespace vqt
