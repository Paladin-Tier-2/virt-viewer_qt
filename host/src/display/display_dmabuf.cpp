#include "display/display_widget.hpp"

#include <QDebug>
#include <QOpenGLContext>
#include <libdrm/drm_fourcc.h>

#include <array>
#include <utility>
#include <vector>

namespace vqt {

std::vector<DmaBufFormat> DisplayWidget::dmaBufFormats() const {
  if (!glReady_ || !isValid() || eglDisplay_ == EGL_NO_DISPLAY ||
      !createImage_ || !destroyImage_ || !imageTargetTexture_)
    return {};

  constexpr std::array formats{DRM_FORMAT_XRGB8888, DRM_FORMAT_ARGB8888,
                               DRM_FORMAT_XBGR8888, DRM_FORMAT_ABGR8888};
  std::vector<DmaBufFormat> result;
  const auto modifiers = reinterpret_cast<PFNEGLQUERYDMABUFMODIFIERSEXTPROC>(
      eglGetProcAddress("eglQueryDmaBufModifiersEXT"));
  const QByteArray extensions(eglQueryString(eglDisplay_, EGL_EXTENSIONS));
  const bool explicitLayouts =
      modifiers &&
      extensions.split(' ').contains("EGL_EXT_image_dma_buf_import_modifiers");
  for (std::uint32_t fourcc : formats) {
    // VirtIO blob scanouts use implicit modifiers on 11.1.3. They still
    // have to pass the real EGL import before registration can succeed.
    result.push_back({fourcc, DRM_FORMAT_MOD_INVALID});
    EGLint count = 0;
    if (!explicitLayouts ||
        !modifiers(eglDisplay_, fourcc, 0, nullptr, nullptr, &count) ||
        count <= 0)
      continue;
    std::vector<EGLuint64KHR> values(count);
    std::vector<EGLBoolean> external(count);
    if (!modifiers(eglDisplay_, fourcc, count, values.data(), external.data(),
                   &count))
      continue;
    for (int i = 0; i < count; ++i) {
      // External-only images need a different texture target and shader.
      if (!external[i] && values[i] != DRM_FORMAT_MOD_INVALID)
        result.push_back({fourcc, values[i]});
    }
  }
  return result;
}

bool DisplayWidget::registerDmaBuf(std::uint64_t id, UniqueFd fd,
                                   const DmaBufLayout &layout) {
  if (!glReady_ || !isValid() || buffers_.contains(id))
    return false;
  makeCurrent();
  if (QOpenGLContext::currentContext() != context())
    return false;
  auto &buffer = buffers_[id];
  buffer.fd = std::move(fd);
  buffer.width = layout.width;
  buffer.height = layout.height;
  buffer.stride = layout.stride;
  buffer.offset = layout.offset;
  buffer.fourcc = layout.format.fourcc;
  buffer.modifier = layout.format.modifier;
  buffer.y0Top = layout.y0Top;
  QString error;
  const bool ok = importDmaBuf(buffer, &error);
  if (!ok) {
    qWarning().noquote() << "DMABUF3 registration failed" << error;
    releaseDmaBuf(buffer);
    buffers_.erase(id);
  }
  doneCurrent();
  return ok;
}

void DisplayWidget::unregisterDmaBuf(std::uint64_t id) {
  auto it = buffers_.find(id);
  if (it == buffers_.end())
    return;
  if (isValid())
    makeCurrent();
  releaseDmaBuf(it->second);
  buffers_.erase(it);
  if (activeBuffer_ == id)
    activeBuffer_ = 0;
  if (isValid())
    doneCurrent();
}

void DisplayWidget::releasePool() {
  for (auto &[id, buffer] : buffers_)
    releaseDmaBuf(buffer);
  buffers_.clear();
  activeBuffer_ = 0;
}

} // namespace vqt
