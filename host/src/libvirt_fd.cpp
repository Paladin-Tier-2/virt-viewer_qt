#include "libvirt_fd.hpp"
#include "unique_fd.hpp"

#include <dlfcn.h>
#include <sys/socket.h>
#include <unistd.h>

#include <stdexcept>
#include <string>

namespace vqt {
namespace {

using VirConnectOpen = void *(*)(const char *);
using VirDomainLookupByName = void *(*)(void *, const char *);
using VirDomainOpenGraphics = int (*)(void *, unsigned int, int, unsigned int);
using VirDomainFree = int (*)(void *);
using VirConnectClose = int (*)(void *);

constexpr unsigned int GraphicsSkipAuthentication = 1U;

class Library {
public:
  Library() : handle_(dlopen("libvirt.so.0", RTLD_LAZY | RTLD_LOCAL)) {
    if (handle_ == nullptr) {
      throw std::runtime_error(std::string("dlopen(libvirt.so.0) failed: ") +
                               dlerror());
    }
    try {
      connectOpen_ = load<VirConnectOpen>("virConnectOpen");
      domainLookupByName_ =
          load<VirDomainLookupByName>("virDomainLookupByName");
      domainOpenGraphics_ =
          load<VirDomainOpenGraphics>("virDomainOpenGraphics");
      domainFree_ = load<VirDomainFree>("virDomainFree");
      connectClose_ = load<VirConnectClose>("virConnectClose");
    } catch (...) {
      dlclose(handle_);
      handle_ = nullptr;
      throw;
    }
  }

  ~Library() {
    if (handle_ != nullptr) {
      dlclose(handle_);
    }
  }

  int openGraphicsFd(const std::string &uri, const std::string &domainName) {
    void *connection = connectOpen_(uri.c_str());
    if (connection == nullptr) {
      throw std::runtime_error("virConnectOpen failed for " + uri);
    }

    void *domain = domainLookupByName_(connection, domainName.c_str());
    if (domain == nullptr) {
      connectClose_(connection);
      throw std::runtime_error("virDomainLookupByName failed for " +
                               domainName);
    }

    int sockets[2] = {-1, -1};
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) != 0) {
      domainFree_(domain);
      connectClose_(connection);
      throw std::runtime_error("socketpair(AF_UNIX) for QEMU display failed");
    }

    UniqueFd viewerFd(sockets[0]);
    UniqueFd qemuFd(sockets[1]);
    const int result = domainOpenGraphics_(domain, 0, qemuFd.get(),
                                           GraphicsSkipAuthentication);
    domainFree_(domain);
    connectClose_(connection);
    if (result < 0) {
      throw std::runtime_error("virDomainOpenGraphics failed; confirm the "
                               "domain is running with a D-Bus display");
    }
    qemuFd.reset();
    return viewerFd.release();
  }

private:
  template <typename Function> Function load(const char *name) {
    dlerror();
    void *symbol = dlsym(handle_, name);
    const char *error = dlerror();
    if (error != nullptr) {
      throw std::runtime_error(std::string("dlsym(") + name +
                               ") failed: " + error);
    }
    return reinterpret_cast<Function>(symbol);
  }

  void *handle_ = nullptr;
  VirConnectOpen connectOpen_ = nullptr;
  VirDomainLookupByName domainLookupByName_ = nullptr;
  VirDomainOpenGraphics domainOpenGraphics_ = nullptr;
  VirDomainFree domainFree_ = nullptr;
  VirConnectClose connectClose_ = nullptr;
};

} // namespace

int openLibvirtGraphicsFd(const std::string &uri,
                          const std::string &domainName) {
  Library libvirt;
  return libvirt.openGraphicsFd(uri, domainName);
}

} // namespace vqt
