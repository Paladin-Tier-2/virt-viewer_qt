#include "display/frame_overlay.hpp"
#include "display/fullscreen_texture_renderer.hpp"

#include <QOpenGLContext>
#include <QOpenGLWidget>
#include <QPainter>
#include <glib.h>

#include <algorithm>
#include <cmath>

namespace vqt {

namespace {
constexpr std::int64_t UpdateUs = 125000;
constexpr int IdleFlushMs       = 250;
constexpr int BarWidth          = 2;
constexpr int Margin            = 10;
constexpr int GraphHeight       = 32;
constexpr int GraphWidth        = FrameHistory::Capacity * BarWidth;
constexpr int LogicalWidth      = GraphWidth + 2 * Margin;
constexpr int LogicalHeight     = 84;
} // namespace

FrameOverlay::FrameOverlay(QOpenGLWidget &widget) : widget_(widget) {
    // Active HUD updates piggyback on guest paintGL passes at 125 ms cadence.
    // This timer only triggers one repaint after frames stop arriving.
    idleTimer_.setSingleShot(true);
    idleTimer_.setInterval(IdleFlushMs);
    QObject::connect(&idleTimer_, &QTimer::timeout, &widget_, [this] {
        if (dirty_) widget_.update();
    });
}

FrameOverlay::~FrameOverlay() {
    idleTimer_.stop();
    if (texture_ != 0 && widget_.isValid() && widget_.context() != nullptr) {
        widget_.makeCurrent();
        if (QOpenGLContext::currentContext() == widget_.context()) {
            widget_.context()->functions()->glDeleteTextures(1, &texture_);
        }
        widget_.doneCurrent();
    }
    texture_ = 0;
}

void FrameOverlay::record(Presentation sample) {
    log_.append(sample);
    if (sample.discarded || !sample.time) return;
    history_.record(sample.time, sample.refresh);
    dirty_ = true;
    if (!idleTimer_.isActive()) idleTimer_.start();
}

void FrameOverlay::reset() {
    idleTimer_.stop();
    history_.clear();
    dirty_        = true;
    lastRenderUs_ = 0;
    widget_.update();
}

void FrameOverlay::releaseGl(QOpenGLFunctions &gl) noexcept {
    if (texture_ != 0) {
        gl.glDeleteTextures(1, &texture_);
        texture_ = 0;
    }
}

void FrameOverlay::discardGlHandle() noexcept {
    texture_      = 0;
    dirty_        = true;
    lastRenderUs_ = 0;
}

void FrameOverlay::rasterize(double dpr) {
    const double scale = std::clamp(dpr, 1.0, 4.0);
    const int pxWidth  = std::max(1, static_cast<int>(std::lround(LogicalWidth * scale)));
    const int pxHeight = std::max(1, static_cast<int>(std::lround(LogicalHeight * scale)));
    if (image_.width() != pxWidth || image_.height() != pxHeight ||
        image_.format() != QImage::Format_RGBA8888_Premultiplied) {
        image_ = QImage(pxWidth, pxHeight, QImage::Format_RGBA8888_Premultiplied);
    }
    image_.setDevicePixelRatio(scale);
    image_.fill(Qt::transparent);

    QPainter painter(&image_);
    auto label = widget_.font();
    label.setPixelSize(13);
    painter.setFont(label);
    const QRect logicalRect(0, 0, LogicalWidth, LogicalHeight);
    painter.fillRect(logicalRect, QColor(12, 17, 24, 225));
    painter.setPen(Qt::white);
    if (!history_.size()) {
        painter.drawText(logicalRect, Qt::AlignCenter, QStringLiteral("Waiting for presentation"));
    } else {
        const auto stats = history_.stats();
        painter.drawText(Margin, 17, QStringLiteral("%1 FPS").arg(stats.fps, 0, 'f', 0));
        painter.drawText(Margin, 35, QStringLiteral("%1 ms avg    %2 ms max")
                                         .arg(stats.meanMs, 0, 'f', 2)
                                         .arg(stats.worstMs, 0, 'f', 2));
        drawGraph(painter);
    }
    renderedDpr_ = scale;
}

void FrameOverlay::paint(QOpenGLFunctions &gl, FullscreenTextureRenderer &renderer,
                         const QSize &viewportPx, double dpr) {
    if (viewportPx.width() <= 0 || viewportPx.height() <= 0) return;

    const auto now     = g_get_monotonic_time();
    const double scale = std::clamp(dpr, 1.0, 4.0);
    const bool due =
        texture_ == 0 || std::abs(scale - renderedDpr_) > 1e-3 ||
        (dirty_ && (!lastRenderUs_ || now < lastRenderUs_ || now - lastRenderUs_ >= UpdateUs));
    if (due) {
        rasterize(scale);
        if (texture_ == 0) {
            gl.glGenTextures(1, &texture_);
        }
        if (texture_ == 0) return;
        gl.glBindTexture(GL_TEXTURE_2D, texture_);
        gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        gl.glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        gl.glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, image_.width(), image_.height(), 0, GL_RGBA,
                        GL_UNSIGNED_BYTE, image_.constBits());
        gl.glBindTexture(GL_TEXTURE_2D, 0);
        dirty_        = false;
        lastRenderUs_ = now;
        idleTimer_.stop();
    }

    const float vw   = static_cast<float>(viewportPx.width());
    const float vh   = static_cast<float>(viewportPx.height());
    const float pxX  = static_cast<float>(std::lround(Margin * scale));
    const float pxY  = static_cast<float>(std::lround(Margin * scale));
    const float pxW  = static_cast<float>(image_.width());
    const float pxH  = static_cast<float>(image_.height());
    const float x0   = (2.0F * pxX / vw) - 1.0F;
    const float x1   = (2.0F * (pxX + pxW) / vw) - 1.0F;
    const float y1   = 1.0F - (2.0F * pxY / vh);
    const float y0   = 1.0F - (2.0F * (pxY + pxH) / vh);
    renderer.renderOverlay(texture_, x0, y0, x1, y1);
}

void FrameOverlay::drawGraph(QPainter &painter) const {
    const auto period = history_.periodUs();
    // Scale to three refresh periods, or 50 ms for unknown output timing.
    const auto scale = period > 0 ? 3 * period : 50000;
    const int bottom = LogicalHeight - Margin;
    int x            = Margin + GraphWidth - history_.size() * BarWidth;
    for (int i = 0; i < history_.size(); ++i, x += BarWidth) {
        const auto dt   = history_.intervalUs(i);
        const int h     = std::clamp<int>(dt * GraphHeight / scale, 1, GraphHeight);
        const bool late = period > 0 && dt > period + period / 2;
        painter.fillRect(x, bottom - h, BarWidth, h,
                         late ? QColor(255, 166, 74) : QColor(65, 213, 184));
    }
}

} // namespace vqt
