#include "libvirt_fd.hpp"

#include <dlfcn.h>
#include <unistd.h>

#include <stdexcept>
#include <string>

namespace vqt {
namespace {

using VirConnectOpen = void *(*)(const char *);
using VirDomainLookupByName = void *(*)(void *, const char *);
using VirDomainOpenGraphicsFd = int (*)(void *, unsigned int, unsigned int);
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
      domainOpenGraphicsFd_ =
          load<VirDomainOpenGraphicsFd>("virDomainOpenGraphicsFD");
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

    const int fd = domainOpenGraphicsFd_(domain, 0, GraphicsSkipAuthentication);
    domainFree_(domain);
    connectClose_(connection);
    if (fd < 0) {
      throw std::runtime_error("virDomainOpenGraphicsFD failed; confirm the "
                               "domain is running with a D-Bus display");
    }
    return fd;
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
  VirDomainOpenGraphicsFd domainOpenGraphicsFd_ = nullptr;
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
