#include "display/dmabuf_snapshot.hpp"
#include "display/frame_fence.hpp"
#include <poll.h>

#include <QGuiApplication>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLExtraFunctions>
#include <QSurfaceFormat>

#include <array>
#include <iostream>

namespace {

int fail(const char *message) {
    std::cerr << message << '\n';
    return 1;
}

} // namespace

int main(int argc, char **argv) {
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM") && qEnvironmentVariableIsEmpty("DISPLAY") &&
        qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY")) {
        qputenv("QT_QPA_PLATFORM", "offscreen");
    }
    QGuiApplication app(argc, argv);
    QSurfaceFormat format;
    format.setRenderableType(QSurfaceFormat::OpenGL);
    format.setVersion(3, 3);
    format.setProfile(QSurfaceFormat::CoreProfile);
    QOpenGLContext context;
    context.setFormat(format);
    if (!context.create() || context.isOpenGLES() || context.format().majorVersion() < 3) {
        std::cerr << "Desktop OpenGL unavailable; skipping snapshot test.\n";
        return 77;
    }

    QOffscreenSurface surface;
    surface.setFormat(context.format());
    surface.create();
    if (!surface.isValid() || !context.makeCurrent(&surface)) {
        std::cerr << "Offscreen OpenGL surface unavailable; skipping.\n";
        return 77;
    }

    auto *gl = context.extraFunctions();
    gl->initializeOpenGLFunctions();
    QOpenGLFramebufferObject source(QSize(8, 8));
    if (!source.isValid() || !source.bind()) {
        return fail("Source framebuffer creation failed");
    }
    gl->glClearColor(1.0F, 0.0F, 0.0F, 1.0F);
    gl->glClear(GL_COLOR_BUFFER_BIT);
    gl->glViewport(1, 2, 4, 5);

    vqt::DmaBufSnapshot snapshot;
    if (snapshot.texture() != 0 || !snapshot.capture(*gl, QSize(8, 8), [&] {
        gl->glBindFramebuffer(GL_READ_FRAMEBUFFER, source.handle());
        gl->glBlitFramebuffer(0, 0, 8, 8, 0, 0, 8, 8, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        return true;
    }, QRect(0, 0, 1, 1))) {
        return fail("Snapshot capture failed");
    }
    vqt::FrameFence fence;
    fence.initialize(eglGetCurrentDisplay());
    auto completion = fence.submit(*gl);
    if (completion) {
        pollfd event{completion.get(), POLLIN, 0};
        if (poll(&event, 1, 2000) != 1 || event.revents != POLLIN) {
            return fail("Snapshot fence did not signal");
        }
    }

    fence.initialize(EGL_NO_DISPLAY);
    if (fence.submit(*gl)) {
        return fail("Fallback submission returned a fence without EGL");
    }

    GLint draw = 0;
    GLint read = 0;
    std::array<GLint, 4> viewport{};
    gl->glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
    gl->glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
    gl->glGetIntegerv(GL_VIEWPORT, viewport.data());
    if (draw != static_cast<GLint>(source.handle()) ||
        read != static_cast<GLint>(source.handle()) ||
        viewport != std::array<GLint, 4>{1, 2, 4, 5}) {
        return fail("Capture did not restore framebuffer/viewport state");
    }
    if (snapshot.texture() == 0 || snapshot.texture() == source.texture()) {
        return fail("Snapshot does not own distinct texture storage");
    }

    // Mutate the producer after capture. The retained snapshot must stay red.
    gl->glClearColor(0.0F, 0.0F, 1.0F, 1.0F);
    gl->glClear(GL_COLOR_BUFFER_BIT);
    GLuint inspection = 0;
    gl->glGenFramebuffers(1, &inspection);
    gl->glBindFramebuffer(GL_FRAMEBUFFER, inspection);
    gl->glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                               snapshot.texture(), 0);
    if (gl->glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        gl->glDeleteFramebuffers(1, &inspection);
        return fail("Could not inspect snapshot texture");
    }
    std::array<GLubyte, 4> pixel{};
    gl->glReadPixels(4, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel.data());
    gl->glBindFramebuffer(GL_FRAMEBUFFER, source.handle());
    gl->glEnable(GL_SCISSOR_TEST);
    gl->glScissor(0, 0, 1, 1);
    if (!snapshot.capture(*gl, QSize(8, 8), [&] {
        gl->glClearColor(0, 1, 0, 1);
        gl->glClear(GL_COLOR_BUFFER_BIT);
        return true;
    }, QRect(2, 0, 3, 2))) {
        return fail("Partial capture failed");
    }
    std::array<GLint, 4> box{};
    gl->glGetIntegerv(GL_SCISSOR_BOX, box.data());
    if (!gl->glIsEnabled(GL_SCISSOR_TEST) || box != std::array<GLint, 4>{0, 0, 1, 1}) {
        return fail("Scissor state leaked");
    }
    gl->glDisable(GL_SCISSOR_TEST);
    gl->glBindFramebuffer(GL_READ_FRAMEBUFFER, inspection);
    const auto matchesDamage = [&] {
        using Pixel = std::array<GLubyte, 4>;
        std::array<Pixel, 64> pixels{};
        gl->glReadPixels(0, 0, 8, 8, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        for (int y = 0; y < 8; ++y) {
            for (int x = 0; x < 8; ++x) {
                const bool changed = x >= 2 && x < 5 && y >= 6;
                if (pixels[8 * y + x] != (changed ? Pixel{0, 255, 0, 255} : pixel)) return false;
            }
        }
        return true;
    };
    if (!matchesDamage())
        return fail("Damage corrupted an unchanged pixel or missed a changed one");
    gl->glDeleteFramebuffers(1, &inspection);
    if (pixel != std::array<GLubyte, 4>{255, 0, 0, 255}) {
        return fail("Producer mutation changed the retained snapshot");
    }

    // At native size the widget FBO is the retained image. Switching targets
    // must initialize every pixel, even on a small first damage hint.
    QOpenGLFramebufferObject widget(QSize(8, 8));
    const auto solid = [&](float red, float green) {
        gl->glClearColor(red, green, 0, 1);
        gl->glClear(GL_COLOR_BUFFER_BIT);
        return true;
    };
    if (!widget.bind() ||
        !snapshot.capture(*gl, widget.size(), [&] { return solid(1, 0); }, QRect(0, 0, 1, 1),
                          widget.handle()) ||
        !snapshot.inWidget() || snapshot.texture() || !snapshot.capture(*gl, widget.size(), [&] {
        return solid(0, 1);
    }, QRect(2, 0, 3, 2), widget.handle())) {
        return fail("Direct capture failed");
    }
    if (!snapshot.preserveWidget(*gl) || snapshot.inWidget() || !snapshot.texture()) {
        return fail("Could not preserve the old widget FBO");
    }
    solid(0, 0); // Simulate Qt discarding its old framebuffer on resize.
    gl->glGenFramebuffers(1, &inspection);
    gl->glBindFramebuffer(GL_READ_FRAMEBUFFER, inspection);
    gl->glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                               snapshot.texture(), 0);
    if (!matchesDamage()) return fail("Preserved widget damage differed from the private snapshot");
    gl->glDeleteFramebuffers(1, &inspection);
    if (!source.bind() ||
        snapshot.capture(*gl, widget.size(), [&] { return solid(1, 0); }, {}, widget.handle()) ||
        snapshot.inWidget()) {
        return fail("Direct capture used the wrong framebuffer");
    }
    if (snapshot.capture(*gl, QSize(8, 8), [] { return false; }) || snapshot.texture() != 0) {
        return fail("Failed capture exposed an invalid frame");
    }
    snapshot.reset();
    if (snapshot.texture() != 0) {
        return fail("Reset did not invalidate the snapshot");
    }
    return 0;
}
