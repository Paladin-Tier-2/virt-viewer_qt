#include "vm/venus.hpp"
#include "unique_fd.hpp"

#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLibrary>
#include <QStandardPaths>
#include <QXmlStreamReader>
#include <glib.h>

#include <cstdlib>
#include <memory>
#include <stdexcept>
#include <sys/socket.h>

namespace vqt {
namespace {
struct Renderer {
    int fdset = -1;
    QByteArray driver;
};

Renderer configuration(const char *xml) {
    Renderer config;
    QXmlStreamReader reader(xml);
    while (!reader.atEnd()) {
        reader.readNext();
        if (!reader.isStartElement() ||
            reader.namespaceUri() != u"http://libvirt.org/schemas/domain/qemu/1.0")
            continue;
        const auto attrs = reader.attributes();
        if (reader.name() == u"property" && attrs.value("name") == u"x-venus-server-fdset") {
            bool ok;
            config.fdset = attrs.value("value").toInt(&ok);
            if (!ok || config.fdset < -1) throw std::runtime_error("Invalid Venus renderer fd set");
        }
        if (reader.name() == u"env" && attrs.value("name") == u"VK_DRIVER_FILES")
            config.driver = attrs.value("value").toUtf8();
    }
    if (reader.hasError()) throw std::runtime_error("Invalid libvirt domain XML");
    return config;
}

UniqueFd rendererSocket(const Renderer &config) {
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
    const char *argv[] = {"/usr/bin/setpriv",
                          "--no-new-privs",
                          "/usr/libexec/virgl_render_server",
                          "--socket-fd",
                          "3",
                          nullptr};

    if (access(argv[2], X_OK)) throw std::runtime_error("Missing /usr/libexec/virgl_render_server");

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

template <typename T> T symbol(QLibrary &lib, const char *name) {
    auto fn = lib.resolve(name);
    if (!fn) throw std::runtime_error(lib.errorString().toStdString());
    return reinterpret_cast<T>(fn);
}
} // namespace

bool startWithVenus(void *domain, const char *xml) {
    const Renderer config = configuration(xml);
    if (config.fdset < 0) return false;

    QLibrary virt("libvirt.so.0"), qemu("libvirt-qemu.so.0");
    using Flags  = int (*)(void *, unsigned);
    using Action = int (*)(void *);
    using Monitor =
        int (*)(void *, const char *, unsigned, int *, unsigned *, int **, char **, unsigned);
    auto saved   = symbol<Flags>(virt, "virDomainHasManagedSaveImage");
    auto start   = symbol<Flags>(virt, "virDomainCreateWithFlags");
    auto resume  = symbol<Action>(virt, "virDomainResume");
    auto state   = symbol<int (*)(void *, int *, int *, unsigned)>(virt, "virDomainGetState");
    auto destroy = symbol<Action>(virt, "virDomainDestroy");
    auto monitor = symbol<Monitor>(qemu, "virDomainQemuMonitorCommandWithFiles");

    if (saved(domain, 0) != 0)
        throw std::runtime_error("Venus needs a cold boot without a managed save");
    // A domain's ICD path runs in the viewer user's security context.
    // Only accept a single system-installed Vulkan manifest.
    if (!config.driver.isEmpty()) {
        QFileInfo manifest(QString::fromUtf8(config.driver));
        if (manifest.canonicalPath() != "/usr/share/vulkan/icd.d" || manifest.isSymLink() ||
            !manifest.isFile() || manifest.suffix() != "json" || manifest.ownerId() != 0)
            throw std::runtime_error("Expected a system Vulkan driver manifest");
    }

    auto socket = rendererSocket(config);
    const auto command =
        QByteArray(R"({"execute":"add-fd","arguments":{"opaque":"venus","fdset-id":)") +
        QByteArray::number(config.fdset) + "}}";

    // QEMU consumes this fd on the first guest GPU initialization. The vCPUs
    // must remain stopped until QMP confirms the requested set is populated.
    constexpr unsigned StartPaused = 1;
    if (start(domain, StartPaused) < 0)
        throw std::runtime_error("Starting paused Venus domain failed");

    try {
        int fd       = socket.get();
        char *result = nullptr;
        int status   = monitor(domain, command.constData(), 1, &fd, nullptr, nullptr, &result, 0);
        std::unique_ptr<char, decltype(&std::free)> reply(result, &std::free);
        if (status < 0 || !result ||
            QJsonDocument::fromJson(result)
                    .object()
                    .value("return")
                    .toObject()
                    .value("fdset-id")
                    .toInt(-1) != config.fdset)
            throw std::runtime_error("Attaching the Venus renderer failed");

        if (resume(domain) < 0) throw std::runtime_error("Resuming the Venus domain failed");
    } catch (...) {
        int current          = 0;
        constexpr int Paused = 3;
        if (state(domain, &current, nullptr, 0) == 0 && current == Paused) destroy(domain);
        throw;
    }
    return true;
}
} // namespace vqt
