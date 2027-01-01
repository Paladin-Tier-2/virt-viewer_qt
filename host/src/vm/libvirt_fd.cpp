#include "vm/libvirt_fd.hpp"
#include "vm/gpu_xml.hpp"
#include "vm/venus.hpp"
#include <QFileInfo>
#include <cstdlib>

#include <dlfcn.h>
#include <sys/socket.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <memory>
#include <stdexcept>
#include <system_error>
#include <thread>

namespace vqt {
namespace {

// Stable virDomainState values from the dynamically loaded libvirt ABI.
enum DomainState {
    Running = 1,
    Blocked = 2,
    Paused  = 3,
    ShutOff = 5
};

constexpr unsigned int GraphicsSkipAuthentication = 1U;

bool localQemu(const std::string &uri) {
    return uri == "qemu:///system" || uri == "qemu:///session";
}

class Library {
    struct Close {
        void operator()(void *handle) const { dlclose(handle); }
    };

    std::unique_ptr<void, Close> handle_{dlopen("libvirt.so.0", RTLD_LAZY | RTLD_LOCAL)};

    template <typename Function> Function load(const char *name) {
        if (!handle_) {
            throw std::runtime_error(std::string("Loading libvirt.so.0: ") + dlerror());
        }
        dlerror();
        auto function = reinterpret_cast<Function>(dlsym(handle_.get(), name));
        if (const char *error = dlerror()) {
            throw std::runtime_error(error);
        }
        return function;
    }

  public:
    using Release                                = int (*)(void *);
    void *(*connect)(const char *)               = load<decltype(connect)>("virConnectOpen");
    Release close                                = load<Release>("virConnectClose");
    void *(*lookup)(void *, const char *)        = load<decltype(lookup)>("virDomainLookupByName");
    Release freeDomain                           = load<Release>("virDomainFree");
    int (*state)(void *, int *, int *, unsigned) = load<decltype(state)>("virDomainGetState");
    char *(*xml)(void *, unsigned)               = load<decltype(xml)>("virDomainGetXMLDesc");
    int (*start)(void *)                         = load<decltype(start)>("virDomainCreate");
    int (*resume)(void *)                        = load<decltype(resume)>("virDomainResume");
    int (*graphics)(void *, unsigned, int,
                    unsigned) = load<decltype(graphics)>("virDomainOpenGraphics");
    const char *(*error)()    = load<decltype(error)>("virGetLastErrorMessage");
};

const Library &library() {
    static const Library lib;
    return lib;
}

struct Guest {
    const Library &lib = library();
    DomainHandle connection{nullptr, lib.close};
    DomainHandle domain{nullptr, lib.freeDomain};
    int state = 0;
    const bool local;

    Guest(const std::string &uri, const std::string &name) : local(localQemu(uri)) {
        connection.reset(lib.connect(uri.c_str()));
        if (!connection)
            throw std::runtime_error(std::string("Opening libvirt connection: ") + lib.error());
        domain.reset(lib.lookup(connection.get(), name.c_str()));
        if (!domain) throw std::runtime_error("Looking up " + name + ": " + lib.error());
        if (lib.state(domain.get(), &state, nullptr, 0) < 0)
            throw std::runtime_error("Reading state of " + name + ": " + lib.error());
        if (state != ShutOff && state != Running && state != Blocked && state != Paused)
            throw std::runtime_error(name + " cannot be opened in libvirt state " +
                                     std::to_string(state));
    }

    QByteArray xml(unsigned flags = 0) const {
        std::unique_ptr<char, decltype(&std::free)> data(lib.xml(domain.get(), flags), &std::free);
        if (!data) throw std::runtime_error(std::string("Reading domain XML: ") + lib.error());
        return data.get();
    }

    // Qt has already selected its EGL vendor. The worker must still be opening
    // the same Venus configuration, even if libvirt resolved a node symlink.
    void verifyGpu(const Gpu &gpu, const GpuConfig &config) const {
        if (config.fdset != gpu.venusFdset)
            throw std::runtime_error("VM Venus configuration changed. Reopen the viewer.");
        if (gpu.source == GpuSource::Unmanaged) return;
        if (config.renderNode != gpu.renderNode) {
            const QFileInfo node(QString::fromUtf8(gpu.renderNode));
            if (config.renderNode.isEmpty() ||
                config.renderNode != node.canonicalFilePath().toUtf8())
                throw std::runtime_error("VM GPU changed during startup. Reopen the viewer.");
        }
        if (gpu.name.isEmpty()) return;
        if ((!config.driver.isEmpty() && config.driver != gpu.vulkanDriver) ||
            (!config.eglVendor.isEmpty() && config.eglVendor != gpu.eglVendor))
            throw std::runtime_error(
                "The VM's Vulkan or EGL driver conflicts with its render node");
    }

    GpuConfig bootConfig(const Gpu &gpu) const {
        if (gpu.source == GpuSource::RunningDomain)
            throw std::runtime_error("VM stopped during reconnect. Reopen the viewer.");
        // Only a one-boot override needs the full XML, including private device settings.
        constexpr unsigned SecureInactive = 1U | 2U;
        auto config = gpu.source == GpuSource::Preference ? gpuConfig(xml(SecureInactive), gpu)
                                                          : gpuConfig(xml());
        if (local) verifyGpu(gpu, config);
        if (config.driver.isEmpty()) config.driver = gpu.vulkanDriver;
        return config;
    }

    void ensureRunning(const std::string &name, const Gpu &gpu) {
        if (state == ShutOff) {
            if (!startWithVenus(connection.get(), domain, bootConfig(gpu)) &&
                lib.start(domain.get()) < 0)
                throw std::runtime_error("Starting " + name + ": " + lib.error());
            return;
        }

        if (gpu.source == GpuSource::SavedDomain || gpu.source == GpuSource::Preference)
            throw std::runtime_error("VM started during GPU selection. Reopen the viewer.");
        if (local) verifyGpu(gpu, gpuConfig(xml()));
        if (state == Paused && lib.resume(domain.get()) < 0)
            throw std::runtime_error("Resuming " + name + ": " + lib.error());
    }
};
} // namespace

Gpu domainGpu(const std::string &uri, const std::string &domainName, const QByteArray &requested) {
    if (!localQemu(uri)) {
        if (requested.isEmpty()) return {};
        throw std::invalid_argument("GPU selection requires a local QEMU domain");
    }
    const Guest guest(uri, domainName);
    const bool coldBoot = guest.state == ShutOff;

    // Follow the domain's Venus node on both cold boot and reconnect. Only an
    // explicit preference at cold boot may override the saved XML.
    const auto config = gpuConfig(guest.xml());
    if (config.fdset < 0) {
        if (requested.isEmpty()) return {};
        throw std::runtime_error("GPU selection requires D-Bus GL and viewer-managed Venus");
    }
    Gpu gpu;
    if (coldBoot && !requested.isEmpty()) {
        gpu        = resolveGpu(requested);
        gpu.source = GpuSource::Preference;
    } else {
        if (config.renderNode.isEmpty())
            throw std::runtime_error("Missing VM render node for viewer-managed Venus");
        gpu = resolveGpu(requested, config.renderNode);
        if (gpu.name.isEmpty()) gpu.renderNode = config.renderNode;
        gpu.source = coldBoot ? GpuSource::SavedDomain : GpuSource::RunningDomain;
    }
    gpu.venusFdset = config.fdset;
    return gpu;
}

UniqueFd openLibvirtGraphicsFd(const std::string &uri, const std::string &domainName,
                               std::stop_token stop, const Gpu &gpu) {
    using namespace std::chrono_literals;
    Guest guest(uri, domainName);
    if (stop.stop_requested()) throw std::runtime_error("Viewer closed during startup");

    // Only a state transition can require waiting for a newly available display.
    const bool transitioned = guest.state == ShutOff || guest.state == Paused;
    guest.ensureRunning(domainName, gpu);
    const auto deadline     = std::chrono::steady_clock::now() + 5s;
    auto delay              = 50ms;
    while (!stop.stop_requested()) {
        int sockets[2];
        if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) != 0) {
            throw std::system_error(errno, std::generic_category(), "QEMU display socketpair");
        }
        UniqueFd viewerFd(sockets[0]);
        UniqueFd qemuFd(sockets[1]);
        if (guest.lib.graphics(guest.domain.get(), 0, qemuFd.get(), GraphicsSkipAuthentication) >=
            0) {
            return viewerFd;
        }
        if (!transitioned || std::chrono::steady_clock::now() + delay > deadline) {
            throw std::runtime_error("Opening D-Bus display for " + domainName + ": " +
                                     guest.lib.error());
        }
        std::this_thread::sleep_for(delay);
        delay = std::min(delay * 2, 500ms);
    }
    throw std::runtime_error("Viewer closed during startup");
}

} // namespace vqt
