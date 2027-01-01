#include "vm/gpu_xml.hpp"
#include "vm/venus.hpp"

#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>
#include <glib.h>

#include <stdexcept>
#include <sys/socket.h>

namespace vqt {
QByteArray GpuConfig::rendererPath() const {
#ifdef VQT_VENUS_INSTALLED_SERVER
    if (driver.startsWith("/usr/share/vulkan/icd.d/nvidia_icd.")) {
        const QDir bin  = QFileInfo(QFile::symLinkTarget("/proc/self/exe")).dir();
        const auto path = bin.exists(VQT_VENUS_BUILD_SERVER) ? VQT_VENUS_BUILD_SERVER
                                                             : VQT_VENUS_INSTALLED_SERVER;
        return QFile::encodeName(QDir::cleanPath(bin.filePath(path)));
    }
#endif
    return "/usr/libexec/virgl_render_server";
}

UniqueFd startVenusRenderer(const GpuConfig &config) {
    // A domain's ICD path runs in the viewer user's security context.
    // Only accept a single system-installed Vulkan manifest.
    if (!config.driver.isEmpty()) systemVulkanManifest(QString::fromUtf8(config.driver));

    int pair[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair))
        throw std::runtime_error("Creating Venus renderer socket failed");
    UniqueFd local(pair[0]), remote(pair[1]);

    const auto dir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + "/venus";
    if (!QDir().mkpath(dir)) throw std::runtime_error("Creating Venus renderer cache failed");

    const auto home    = dir.toUtf8();
    const auto cache   = "XDG_CACHE_HOME=" + home;
    const auto base    = "HOME=" + home;
    const auto runtime = "XDG_RUNTIME_DIR=" + qgetenv("XDG_RUNTIME_DIR");
    const auto driver  = "VK_DRIVER_FILES=" + config.driver;
    const char *env[]  = {"PATH=/usr/bin:/bin",
                          "LANG=C.UTF-8",
                          base.constData(),
                          cache.constData(),
                          runtime.constData(),
                          config.driver.isEmpty() ? nullptr : driver.constData(),
                          nullptr};
    const auto server  = config.rendererPath();
    const char *argv[] = {
        "/usr/bin/setpriv", "--no-new-privs", server.constData(), "--socket-fd", "3", nullptr};

    if (access(server.constData(), X_OK))
        throw std::runtime_error("Cannot execute Venus renderer " + server.toStdString());
    qInfo().noquote() << "Venus renderer:" << server << config.driver;

    // The renderer belongs to the guest. Detach it from the viewer and keep
    // only its socket open so that QEMU's exit ends the renderer session.
    const int childFd = 3;
    GError *error     = nullptr;
    if (!g_spawn_async_with_pipes_and_fds(
            home.constData(), argv, env, G_SPAWN_DEFAULT, [](gpointer) { setsid(); }, nullptr, -1,
            -1, -1, &pair[1], &childFd, 1, nullptr, nullptr, nullptr, nullptr, &error)) {
        std::string message = error->message;
        g_error_free(error);
        throw std::runtime_error(message);
    }
    return local;
}

} // namespace vqt
