#include "vm/venus.hpp"
#include "vm/gpu_xml.hpp"

#include <QJsonDocument>
#include <QJsonObject>
#include <QLibrary>

#include <cstdlib>
#include <memory>
#include <poll.h>
#include <stdexcept>

namespace vqt {
namespace {
template <typename T> T symbol(QLibrary &lib, const char *name) {
    auto fn = lib.resolve(name);
    if (!fn) throw std::runtime_error(lib.errorString().toStdString());
    return reinterpret_cast<T>(fn);
}
} // namespace

bool startWithVenus(void *connection, DomainHandle &domain, const GpuConfig &config) {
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

    if (saved(domain.get(), 0) != 0)
        throw std::runtime_error("Venus needs a cold boot without a managed save");

    auto socket = startVenusRenderer(config);
    const auto command =
        QByteArray(R"({"execute":"add-fd","arguments":{"opaque":"venus","fdset-id":)") +
        QByteArray::number(config.fdset) + "}}";

    // QEMU consumes this fd on the first guest GPU initialization. The vCPUs
    // must remain stopped until QMP confirms the requested set is populated.
    constexpr unsigned StartPaused = 1;
    if (!config.bootXml.isEmpty()) {
        // Same name and UUID: libvirt keeps the stored definition intact.
        constexpr unsigned Validate = 1U << 4;
        using Create                = void *(*)(void *, const char *, unsigned);
        auto create                 = symbol<Create>(virt, "virDomainCreateXML");
        auto *live = create(connection, config.bootXml.constData(), StartPaused | Validate);
        if (!live) {
            auto error = symbol<const char *(*)()>(virt, "virGetLastErrorMessage");
            throw std::runtime_error(std::string("Starting GPU-selected domain: ") + error());
        }
        domain.reset(live);
    } else if (start(domain.get(), StartPaused) < 0) {
        throw std::runtime_error("Starting paused Venus domain failed");
    }

    try {
        int fd       = socket.get();
        char *result = nullptr;
        int status =
            monitor(domain.get(), command.constData(), 1, &fd, nullptr, nullptr, &result, 0);
        std::unique_ptr<char, decltype(&std::free)> reply(result, &std::free);
        if (status < 0 || !result ||
            QJsonDocument::fromJson(result)
                    .object()
                    .value("return")
                    .toObject()
                    .value("fdset-id")
                    .toInt(-1) != config.fdset)
            throw std::runtime_error("Attaching the Venus renderer failed");

        // QMP can accept the socket even if the server failed while QEMU started.
        pollfd renderer{fd, 0, 0};
        if (poll(&renderer, 1, 0) > 0 && (renderer.revents & (POLLERR | POLLHUP | POLLNVAL)))
            throw std::runtime_error("Venus renderer exited before the VM resumed");

        if (resume(domain.get()) < 0) throw std::runtime_error("Resuming the Venus domain failed");
    } catch (const std::exception &error) {
        int current          = 0;
        constexpr int Paused = 3;
        if (state(domain.get(), &current, nullptr, 0) < 0 ||
            (current == Paused && destroy(domain.get()) < 0))
            throw std::runtime_error(std::string(error.what()) +
                                     ". Check the VM state before reconnecting.");
        throw;
    }
    return true;
}
} // namespace vqt
