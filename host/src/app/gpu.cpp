#include "app/gpu.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QSysInfo>

#include <stdexcept>
#include <unistd.h>

namespace vqt {
namespace {

// Read the PCI vendor from sysfs without opening a device or loading a driver.
QByteArray renderVendor(const QString &target) {
    QFile vendor("/sys/class/drm/" + QFileInfo(target).fileName() + "/device/vendor");
    if (!vendor.open(QIODevice::ReadOnly)) return {};
    const auto id = vendor.readLine().trimmed();
    if (id == "0x1002") return "amd";
    if (id == "0x10de") return "nvidia";
    return {};
}

QByteArray systemManifest(const QString &path) {
    const QFileInfo file(path);
    if (!file.isFile() || !file.isReadable() || file.ownerId() != 0 || file.isSymLink() ||
        file.canonicalFilePath() != path) {
        throw std::runtime_error("Expected a readable, root-owned GPU manifest at " +
                                 path.toStdString());
    }
    return path.toUtf8();
}

QByteArray vulkanManifest(const QString &driver) {
    const auto base   = "/usr/share/vulkan/icd.d/" + driver + "_icd";
    const auto native = base + "." + QSysInfo::buildCpuArchitecture() + ".json";
    return systemVulkanManifest(QFileInfo::exists(native) ? native : base + ".json");
}

} // namespace

QByteArray systemVulkanManifest(const QString &path) {
    const QFileInfo file(path);
    if (file.path() != "/usr/share/vulkan/icd.d" || file.suffix() != "json")
        throw std::runtime_error("Expected a system Vulkan driver manifest");
    return systemManifest(path);
}

Gpu resolveGpu(const QByteArray &requested, const QByteArray &domainNode) {
    if (domainNode.isEmpty() && requested != "amd" && requested != "nvidia")
        throw std::invalid_argument("GPU must be amd or nvidia");

    Gpu gpu;
    const QDir nodes("/dev/dri/by-path");
    for (const auto &node : nodes.entryInfoList({"pci-*-render"}, QDir::System | QDir::Files)) {
        const auto path   = node.filePath().toUtf8();
        const auto target = node.canonicalFilePath();
        if (!node.isSymLink() || !target.startsWith("/dev/dri/renderD")) continue;
        if (!domainNode.isEmpty() && domainNode != path && domainNode != target.toUtf8()) continue;

        const auto name = renderVendor(target);
        // An existing VM on another vendor still uses Qt's default path without a preference.
        if (name.isEmpty() && !domainNode.isEmpty() && requested.isEmpty()) return {};
        if (name.isEmpty() || (domainNode.isEmpty() && name != requested)) continue;
        if (!gpu.renderNode.isEmpty())
            throw std::runtime_error("Multiple " + name.toStdString() + " render nodes in " +
                                     nodes.path().toStdString());
        gpu.name       = name;
        gpu.renderNode = path;
    }

    if (gpu.renderNode.isEmpty()) {
        if (!domainNode.isEmpty())
            throw std::runtime_error("Missing or unsupported VM render node " +
                                     domainNode.toStdString());
        throw std::runtime_error("No " + requested.toStdString() + " render node in " +
                                 nodes.path().toStdString());
    }
    if (access(gpu.renderNode.constData(), R_OK | W_OK))
        throw std::runtime_error("Need read/write access to " + gpu.renderNode.toStdString());

    const bool amd   = gpu.name == "amd";
    gpu.vulkanDriver = vulkanManifest(amd ? "radeon" : "nvidia");
    gpu.eglVendor    = systemManifest(amd ? "/usr/share/glvnd/egl_vendor.d/50_mesa.json"
                                          : "/usr/share/glvnd/egl_vendor.d/10_nvidia.json");
    return gpu;
}

void configureViewerGpu(const Gpu &gpu) {
    if (gpu.name.isEmpty()) return;

    // Qt can initialize Wayland EGL during QApplication construction.
    qputenv("__EGL_VENDOR_LIBRARY_FILENAMES", gpu.eglVendor);
    qputenv("VK_DRIVER_FILES", gpu.vulkanDriver);
    for (const auto *key : GpuOverrides)
        qunsetenv(key);

    if (gpu.name == "amd") {
        auto pci = gpu.renderNode.mid(gpu.renderNode.lastIndexOf('/') + 1);
        pci.chop(sizeof("-render") - 1);
        qputenv("DRI_PRIME", pci.replace(':', '_').replace('.', '_'));
    } else {
        qputenv("__NV_PRIME_RENDER_OFFLOAD", "1");
        qputenv("__GLX_VENDOR_LIBRARY_NAME", "nvidia");
    }
}

void verifyViewerGpu(QOpenGLContext &context, const Gpu &gpu) {
    if (gpu.name.isEmpty()) return;

    auto *gl = context.functions();
    const QByteArray vendor(reinterpret_cast<const char *>(gl->glGetString(GL_VENDOR)));
    const QByteArray renderer(reinterpret_cast<const char *>(gl->glGetString(GL_RENDERER)));
    const bool nvidia  = gpu.name == "nvidia";
    const bool matches = nvidia ? vendor.contains("NVIDIA") : vendor.contains("AMD");
    if (!matches)
        throw std::runtime_error("Unexpected OpenGL renderer for " + gpu.name.toStdString() + ": " +
                                 renderer.toStdString());
    if (nvidia &&
        (!context.isOpenGLES() || !context.hasExtension("GL_OES_EGL_image_external_essl3")))
        throw std::runtime_error("NVIDIA requires OpenGL ES external texture sampling");
    qInfo().noquote() << "Viewer GPU:" << renderer << gpu.renderNode;
}
} // namespace vqt
