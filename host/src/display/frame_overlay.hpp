#pragma once

#include "display/frame_history.hpp"
#include "display/frame_log.hpp"

#include <QImage>
#include <QOpenGLFunctions>
#include <QSize>
#include <QTimer>

#include <cstdint>

class QOpenGLWidget;

namespace vqt {

class FullscreenTextureRenderer;

// Renders presentation metrics as an OpenGL quad inside paintGL so updating the
// HUD never creates a Qt Wayland backing-store commit or discards frames.
class FrameOverlay final {
  public:
    explicit FrameOverlay(QOpenGLWidget &widget);
    ~FrameOverlay();

    void record(Presentation sample);
    void paint(QOpenGLFunctions &gl, FullscreenTextureRenderer &renderer, const QSize &viewportPx,
               double dpr);
    void reset();
    void releaseGl(QOpenGLFunctions &gl) noexcept;
    void discardGlHandle() noexcept;

  private:
    void rasterize(double dpr);
    void drawGraph(QPainter &painter) const;

    QOpenGLWidget &widget_;
    FrameHistory history_;
    FrameLog log_;
    QTimer idleTimer_;
    QImage image_;
    GLuint texture_            = 0;
    double renderedDpr_        = 0.0;
    std::int64_t lastRenderUs_ = 0;
    bool dirty_                = true;
};

} // namespace vqt
