#pragma once

#include <QOpenGLFramebufferObject>
#include <QOpenGLFunctions>
#include <QRect>
#include <QSize>

#include <functional>
#include <memory>

namespace vqt {

class DmaBufSnapshot final {
  public:
    // A nonzero target is the current, preserved Qt widget FBO at scanout size.
    // Otherwise retain a private texture for scaled or transient surfaces.
    // The caller must complete GPU reads before acknowledging the producer.
    bool capture(QOpenGLFunctions &gl, const QSize &size, const std::function<bool()> &draw,
                 const QRect &damage = {}, GLuint target = 0);

    bool inWidget() const noexcept { return widgetFbo_ != 0; }

    bool preserveWidget(QOpenGLFunctions &gl);
    GLuint texture() const noexcept;
    void reset() noexcept;

  private:
    std::unique_ptr<QOpenGLFramebufferObject> framebuffer_;
    GLuint widgetFbo_ = 0;
    QSize size_;
};

} // namespace vqt
