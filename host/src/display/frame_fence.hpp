#pragma once

#include "unique_fd.hpp"
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <QOpenGLFunctions>

namespace vqt {

// Export a sync_file for all preceding reads in the current EGL context.
class FrameFence {
  public:
    void initialize(EGLDisplay display);
    UniqueFd submit(QOpenGLFunctions &gl) const;

  private:
    EGLDisplay display_                          = EGL_NO_DISPLAY;
    PFNEGLCREATESYNCKHRPROC create_              = nullptr;
    PFNEGLDESTROYSYNCKHRPROC destroy_            = nullptr;
    PFNEGLDUPNATIVEFENCEFDANDROIDPROC duplicate_ = nullptr;
};

} // namespace vqt
