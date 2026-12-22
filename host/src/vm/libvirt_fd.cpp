#include "vm/libvirt_fd.hpp"
#include "vm/venus.hpp"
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

} // namespace

UniqueFd openLibvirtGraphicsFd(const std::string &uri, const std::string &domainName,
                               std::stop_token stop) {
    using namespace std::chrono_literals;
    static const Library lib;
    using Handle = std::unique_ptr<void, Library::Release>;
    Handle connection(lib.connect(uri.c_str()), lib.close);
    if (!connection) {
        throw std::runtime_error(std::string("Opening libvirt connection: ") + lib.error());
    }
    Handle domain(lib.lookup(connection.get(), domainName.c_str()), lib.freeDomain);
    if (!domain) {
        throw std::runtime_error("Looking up " + domainName + ": " + lib.error());
    }

    int state = 0;
    if (lib.state(domain.get(), &state, nullptr, 0) < 0) {
        throw std::runtime_error("Reading state of " + domainName + ": " + lib.error());
    }
    if (stop.stop_requested()) {
        throw std::runtime_error("Viewer closed during startup");
    }
    switch (state) {
    case Running:
    case Blocked:
        break;
    case ShutOff: {
        std::unique_ptr<char, decltype(&std::free)> xml(lib.xml(domain.get(), 0), &std::free);
        if (!xml) throw std::runtime_error(std::string("Reading domain XML: ") + lib.error());
        if (!startWithVenus(domain.get(), xml.get()) && lib.start(domain.get()) < 0) {
            throw std::runtime_error("Starting " + domainName + ": " + lib.error());
        }
        break;
    }
    case Paused:
        if (lib.resume(domain.get()) < 0) {
            throw std::runtime_error("Resuming " + domainName + ": " + lib.error());
        }
        break;
    default:
        throw std::runtime_error(domainName + " cannot be opened in libvirt state " +
                                 std::to_string(state));
    }

    // Only a state transition can require waiting for a newly available display.
    const bool transitioned = state == ShutOff || state == Paused;
    const auto deadline     = std::chrono::steady_clock::now() + 5s;
    auto delay              = 50ms;
    while (!stop.stop_requested()) {
        int sockets[2];
        if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) != 0) {
            throw std::system_error(errno, std::generic_category(), "QEMU display socketpair");
        }
        UniqueFd viewerFd(sockets[0]);
        UniqueFd qemuFd(sockets[1]);
        if (lib.graphics(domain.get(), 0, qemuFd.get(), GraphicsSkipAuthentication) >= 0) {
            return viewerFd;
        }
        if (!transitioned || std::chrono::steady_clock::now() + delay > deadline) {
            throw std::runtime_error("Opening D-Bus display for " + domainName + ": " +
                                     lib.error());
        }
        std::this_thread::sleep_for(delay);
        delay = std::min(delay * 2, 500ms);
    }
    throw std::runtime_error("Viewer closed during startup");
}

} // namespace vqt
