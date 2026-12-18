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
  // Capture into a private, GPU-resident texture while the producer is blocked.
  // The caller must complete GPU reads before acknowledging the producer.
  bool capture(QOpenGLFunctions &gl, const QSize &size,
               const std::function<bool()> &draw, const QRect &damage = {});
  GLuint texture() const noexcept;
  void reset() noexcept;

private:
  std::unique_ptr<QOpenGLFramebufferObject> framebuffer_;
  bool ready_ = false;
};

} // namespace vqt
