#pragma once

#include "unique_fd.hpp"

#include <memory>

namespace vqt {
struct GpuConfig;
using DomainHandle = std::unique_ptr<void, int (*)(void *)>;

UniqueFd startVenusRenderer(const GpuConfig &config);

// Returns false for domains that use QEMU's ordinary renderer startup.
bool startWithVenus(void *connection, DomainHandle &domain, const GpuConfig &config);
} // namespace vqt
