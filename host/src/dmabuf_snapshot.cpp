#include "dmabuf_snapshot.hpp"

#include <array>

namespace vqt {
namespace {

struct FramebufferState {
  explicit FramebufferState(QOpenGLFunctions &functions) : gl(functions) {
    gl.glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
    gl.glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
    gl.glGetIntegerv(GL_VIEWPORT, viewport.data());
    scissorEnabled = gl.glIsEnabled(GL_SCISSOR_TEST);
    gl.glGetIntegerv(GL_SCISSOR_BOX, scissor.data());
  }

  ~FramebufferState() {
    gl.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(draw));
    gl.glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(read));
    gl.glScissor(scissor[0], scissor[1], scissor[2], scissor[3]);
    if (scissorEnabled) {
      gl.glEnable(GL_SCISSOR_TEST);
    } else {
      gl.glDisable(GL_SCISSOR_TEST);
    }
    gl.glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
  }

  QOpenGLFunctions &gl;
  GLboolean scissorEnabled = false;
  std::array<GLint, 4> scissor{};
  GLint draw = 0;
  GLint read = 0;
  std::array<GLint, 4> viewport{};
};

} // namespace

bool DmaBufSnapshot::capture(QOpenGLFunctions &gl, const QSize &size,
                             const std::function<bool()> &draw, const QRect &damage) {
  const bool partial = ready_ && framebuffer_->size() == size &&
                       damage.isValid() && QRect(QPoint(), size).contains(damage);
  ready_ = false;
  if (size.isEmpty() || !draw) {
    return false;
  }

  FramebufferState previous(gl);
  if (!framebuffer_ || framebuffer_->size() != size) {
    QOpenGLFramebufferObjectFormat format;
    format.setInternalTextureFormat(GL_RGBA8);
    format.setSamples(0);
    framebuffer_ =
        std::make_unique<QOpenGLFramebufferObject>(size, format);
  }
  if (!framebuffer_->isValid() || !framebuffer_->bind()) {
    reset();
    return false;
  }

  gl.glViewport(0, 0, size.width(), size.height());
  if (partial) {
    // The snapshot is already oriented for display, regardless of source Y.
    gl.glEnable(GL_SCISSOR_TEST);
    gl.glScissor(damage.x(), size.height() - damage.y() - damage.height(),
                 damage.width(), damage.height());
  } else {
    gl.glDisable(GL_SCISSOR_TEST);
  }
  const bool drawn = draw();
  const GLenum error = gl.glGetError();
  ready_ = drawn && error == GL_NO_ERROR;
  return ready_;
}

GLuint DmaBufSnapshot::texture() const noexcept {
  return ready_ && framebuffer_ ? framebuffer_->texture() : 0;
}

void DmaBufSnapshot::reset() noexcept {
  ready_ = false;
  framebuffer_.reset();
}

} // namespace vqt
