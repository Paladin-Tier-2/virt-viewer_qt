#include "app/gpu.hpp"
#include "test_support.hpp"
#include "vm/gpu_xml.hpp"

#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>

namespace {

// Optional hardware check: pass the installed GPU names to test_gpu.
void checkInstalledGpu(const QByteArray &name) {
    const auto gpu = vqt::resolveGpu(name);
    CHECK(gpu.name == name);
    CHECK(gpu.renderNode.startsWith("/dev/dri/by-path/pci-"));
    CHECK(gpu.renderNode.endsWith("-render"));
    const auto target = QFileInfo(QString::fromUtf8(gpu.renderNode)).canonicalFilePath();
    QFile vendor("/sys/class/drm/" + QFileInfo(target).fileName() + "/device/vendor");
    CHECK(vendor.open(QIODevice::ReadOnly));
    CHECK(vendor.readLine().trimmed() == (name == "amd" ? "0x1002" : "0x10de"));
    CHECK(gpu.vulkanDriver.contains(name == "amd" ? "/radeon_icd." : "/nvidia_icd."));
    CHECK(vqt::systemVulkanManifest(QString::fromUtf8(gpu.vulkanDriver)) == gpu.vulkanDriver);
    CHECK(gpu.eglVendor.endsWith(name == "amd" ? "/50_mesa.json" : "/10_nvidia.json"));

    const auto *other = name == "amd" ? "nvidia" : "amd";
    CHECK(vqt::resolveGpu(other, target.toUtf8()).renderNode == gpu.renderNode);
    CHECK(vqt::resolveGpu(other, gpu.renderNode).name == name);
}

} // namespace

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    vqt::GpuConfig config;
    constexpr char systemServer[] = "/usr/libexec/virgl_render_server";
    CHECK(config.rendererPath() == systemServer);
    config.driver = "/usr/share/vulkan/icd.d/radeon_icd.x86_64.json";
    CHECK(config.rendererPath() == systemServer);
    config.driver           = "/usr/share/vulkan/icd.d/nvidia_icd.x86_64.json";
    const auto nvidiaServer = config.rendererPath();
    config.driver           = "/usr/share/vulkan/icd.d/nvidia_icd.json";
    CHECK(config.rendererPath() == nvidiaServer);
#ifdef VQT_TEST_VENUS_SERVER
    CHECK(config.rendererPath() == VQT_TEST_VENUS_SERVER);
    CHECK(QFileInfo(QFile::decodeName(config.rendererPath())).isExecutable());
#else
    CHECK(config.rendererPath() == systemServer);
#endif

    try {
        vqt::resolveGpu("unknown");
        CHECK(false);
    } catch (const std::invalid_argument &) {
    }
    bool rejected = false;
    try {
        vqt::resolveGpu("amd", "/dev/dri/missing");
    } catch (const std::runtime_error &error) {
        rejected = QByteArray(error.what()).contains("/dev/dri/missing");
    }
    CHECK(rejected);

    for (const auto *path : {"/tmp/driver.json", "/usr/share/vulkan/icd.d/driver.so",
                             "/usr/share/vulkan/icd.d/../icd.d/nvidia_icd.x86_64.json"}) {
        rejected = false;
        try {
            vqt::systemVulkanManifest(path);
        } catch (const std::runtime_error &) {
            rejected = true;
        }
        CHECK(rejected);
    }

    const vqt::Gpu amd{"amd", "/dev/dri/by-path/pci-0000:0a:00.1-render", "radeon.json",
                       "mesa.json"};
    const vqt::Gpu nvidia{"nvidia", "/dev/dri/by-path/pci-0000:01:00.0-render", "nv.json",
                          "egl.json"};
    qputenv("DRI_PRIME", "1");
    qputenv("VK_ICD_FILENAMES", "stale.json");
    qputenv("VK_LOADER_DRIVERS_DISABLE", "*");
    qputenv("__NV_PRIME_RENDER_OFFLOAD_PROVIDER", "stale");
    vqt::configureViewerGpu({});
    CHECK(qgetenv("DRI_PRIME") == "1");
    CHECK(qgetenv("VK_ICD_FILENAMES") == "stale.json");

    vqt::configureViewerGpu(nvidia);
    CHECK(qgetenv("__EGL_VENDOR_LIBRARY_FILENAMES") == nvidia.eglVendor);
    CHECK(qgetenv("VK_DRIVER_FILES") == nvidia.vulkanDriver);
    CHECK(qgetenv("__NV_PRIME_RENDER_OFFLOAD") == "1");
    CHECK(qgetenv("__GLX_VENDOR_LIBRARY_NAME") == "nvidia");
    CHECK(!qEnvironmentVariableIsSet("DRI_PRIME"));
    CHECK(!qEnvironmentVariableIsSet("VK_ICD_FILENAMES"));
    CHECK(!qEnvironmentVariableIsSet("VK_LOADER_DRIVERS_DISABLE"));
    CHECK(!qEnvironmentVariableIsSet("__NV_PRIME_RENDER_OFFLOAD_PROVIDER"));

    qputenv("__VK_LAYER_NV_optimus", "NVIDIA_only");
    vqt::configureViewerGpu(amd);
    CHECK(qgetenv("__EGL_VENDOR_LIBRARY_FILENAMES") == amd.eglVendor);
    CHECK(qgetenv("VK_DRIVER_FILES") == amd.vulkanDriver);
    CHECK(qgetenv("DRI_PRIME") == "pci-0000_0a_00_1");
    CHECK(!qEnvironmentVariableIsSet("__NV_PRIME_RENDER_OFFLOAD"));
    CHECK(!qEnvironmentVariableIsSet("__GLX_VENDOR_LIBRARY_NAME"));
    CHECK(!qEnvironmentVariableIsSet("__VK_LAYER_NV_optimus"));

    for (int i = 1; i < argc; ++i)
        checkInstalledGpu(argv[i]);
}
