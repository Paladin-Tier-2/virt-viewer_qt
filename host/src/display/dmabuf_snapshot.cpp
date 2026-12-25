#include "display/dmabuf_snapshot.hpp"

#include <QOpenGLContext>
#include <QOpenGLExtraFunctions>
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
                             const std::function<bool()> &draw, const QRect &damage,
                             GLuint target) {
    const bool validDamage   = size_ == size && damage.isValid() && QRect(QPoint(), size).contains(damage);
    const bool promoteToWidget = validDamage && target != 0 && widgetFbo_ == 0 && framebuffer_ &&
                                 framebuffer_->size() == size;
    const bool partial = validDamage && (widgetFbo_ == target || promoteToWidget);
    size_              = {};
    widgetFbo_         = 0;
    if (size.isEmpty() || !draw) return false;

    FramebufferState previous(gl);
    if (target) {
        if (static_cast<GLuint>(previous.draw) != target) return false;
        if (promoteToWidget) {
            gl.glDisable(GL_SCISSOR_TEST);
            gl.glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer_->handle());
            QOpenGLContext::currentContext()->extraFunctions()->glBlitFramebuffer(
                0, 0, size.width(), size.height(), 0, 0, size.width(), size.height(),
                GL_COLOR_BUFFER_BIT, GL_NEAREST);
        }
        framebuffer_.reset();
    } else {
        if (!framebuffer_ || framebuffer_->size() != size) {
            QOpenGLFramebufferObjectFormat format;
            format.setInternalTextureFormat(GL_RGBA8);
            format.setSamples(0);
            framebuffer_ = std::make_unique<QOpenGLFramebufferObject>(size, format);
        }
        if (!framebuffer_->isValid() || !framebuffer_->bind()) {
            reset();
            return false;
        }
    }

    gl.glViewport(0, 0, size.width(), size.height());
    if (partial) {
        // The snapshot is already oriented for display, regardless of source Y.
        gl.glEnable(GL_SCISSOR_TEST);
        gl.glScissor(damage.x(), size.height() - damage.y() - damage.height(), damage.width(),
                     damage.height());
    } else {
        gl.glDisable(GL_SCISSOR_TEST);
    }
    const bool drawn   = draw();
    const GLenum error = gl.glGetError();
    if (!drawn || error != GL_NO_ERROR) return false;
    size_      = size;
    widgetFbo_ = target;
    return true;
}

bool DmaBufSnapshot::preserveWidget(QOpenGLFunctions &gl) {
    if (!widgetFbo_) return true;

    // Qt is about to replace its FBO. Retain the last complete image even if
    // the guest stays idle throughout a resize or screen scale transition.
    const GLuint source = widgetFbo_;
    const QSize size    = size_;
    return capture(gl, size, [&] {
        gl.glBindFramebuffer(GL_READ_FRAMEBUFFER, source);
        QOpenGLContext::currentContext()->extraFunctions()->glBlitFramebuffer(
            0, 0, size.width(), size.height(), 0, 0, size.width(), size.height(),
            GL_COLOR_BUFFER_BIT, GL_NEAREST);
        return true;
    });
}

GLuint DmaBufSnapshot::texture() const noexcept {
    return !size_.isEmpty() && framebuffer_ ? framebuffer_->texture() : 0;
}

void DmaBufSnapshot::reset() noexcept {
    size_      = {};
    widgetFbo_ = 0;
    framebuffer_.reset();
}

} // namespace vqt
