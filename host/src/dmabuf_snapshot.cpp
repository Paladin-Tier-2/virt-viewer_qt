#include "dmabuf_snapshot.hpp"

#include <array>

namespace vqt {
namespace {

struct FramebufferState {
  explicit FramebufferState(QOpenGLFunctions &functions) : gl(functions) {
    gl.glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
    gl.glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
    gl.glGetIntegerv(GL_VIEWPORT, viewport.data());
  }

  ~FramebufferState() {
    gl.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(draw));
    gl.glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(read));
    gl.glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
  }

  QOpenGLFunctions &gl;
  GLint draw = 0;
  GLint read = 0;
  std::array<GLint, 4> viewport{};
};

} // namespace

bool DmaBufSnapshot::capture(QOpenGLFunctions &gl, const QSize &size,
                             const std::function<bool()> &draw) {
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
