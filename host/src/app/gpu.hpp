#pragma once

#include <QByteArray>

class QOpenGLContext;

namespace vqt {

enum class GpuSource {
    Unmanaged,
    Preference,
    SavedDomain,
    RunningDomain
};

// A one-boot selection replaces stale overrides in both Qt and QEMU.
inline constexpr const char *GpuOverrides[] = {"DRI_PRIME",
                                               "GBM_BACKEND",
                                               "LIBGL_ALWAYS_SOFTWARE",
                                               "MESA_LOADER_DRIVER_OVERRIDE",
                                               "MESA_VK_DEVICE_SELECT",
                                               "VK_ADD_DRIVER_FILES",
                                               "VK_ICD_FILENAMES",
                                               "VK_LOADER_DRIVERS_DISABLE",
                                               "VK_LOADER_DRIVERS_SELECT",
                                               "__EGL_VENDOR_LIBRARY_DIRS",
                                               "__GLX_VENDOR_LIBRARY_NAME",
                                               "__NV_PRIME_RENDER_OFFLOAD",
                                               "__NV_PRIME_RENDER_OFFLOAD_PROVIDER",
                                               "__VK_LAYER_NV_optimus"};

struct Gpu {
    QByteArray name;
    QByteArray renderNode;
    QByteArray vulkanDriver;
    QByteArray eglVendor;
    GpuSource source = GpuSource::Unmanaged;
    int venusFdset   = -1;
};

Gpu resolveGpu(const QByteArray &requested, const QByteArray &domainNode = {});
QByteArray systemVulkanManifest(const QString &path);
void configureViewerGpu(const Gpu &gpu);
void verifyViewerGpu(QOpenGLContext &context, const Gpu &gpu);

} // namespace vqt
