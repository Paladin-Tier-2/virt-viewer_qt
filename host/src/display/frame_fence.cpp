#include "display/frame_fence.hpp"
#include <QByteArray>

namespace vqt {

void FrameFence::initialize(EGLDisplay display) {
    display_ = EGL_NO_DISPLAY;
    if (display == EGL_NO_DISPLAY || !QByteArray(eglQueryString(display, EGL_EXTENSIONS))
                                          .split(' ')
                                          .contains("EGL_ANDROID_native_fence_sync")) {
        return;
    }
    create_    = reinterpret_cast<PFNEGLCREATESYNCKHRPROC>(eglGetProcAddress("eglCreateSyncKHR"));
    destroy_   = reinterpret_cast<PFNEGLDESTROYSYNCKHRPROC>(eglGetProcAddress("eglDestroySyncKHR"));
    duplicate_ = reinterpret_cast<PFNEGLDUPNATIVEFENCEFDANDROIDPROC>(
        eglGetProcAddress("eglDupNativeFenceFDANDROID"));
    if (create_ && destroy_ && duplicate_) {
        display_ = display;
    }
}

UniqueFd FrameFence::submit(QOpenGLFunctions &gl) const {
    if (display_ != EGL_NO_DISPLAY) {
        auto sync = create_(display_, EGL_SYNC_NATIVE_FENCE_ANDROID, nullptr);
        if (sync != EGL_NO_SYNC_KHR) {
            gl.glFlush();
            UniqueFd fd(duplicate_(display_, sync));
            destroy_(display_, sync);
            if (fd) {
                return fd;
            }
        }
    }
    gl.glFinish();
    return UniqueFd{};
}
} // namespace vqt
