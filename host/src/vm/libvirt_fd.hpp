#pragma once

#include "app/gpu.hpp"
#include "unique_fd.hpp"

#include <stop_token>
#include <string>

namespace vqt {

Gpu domainGpu(const std::string &uri, const std::string &domainName, const QByteArray &requested);
UniqueFd openLibvirtGraphicsFd(const std::string &uri, const std::string &domainName,
                               std::stop_token stop = {}, const Gpu &gpu = {});

} // namespace vqt
