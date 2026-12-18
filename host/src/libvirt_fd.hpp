#pragma once

#include "unique_fd.hpp"

#include <stop_token>
#include <string>

namespace vqt {

UniqueFd openLibvirtGraphicsFd(const std::string &uri,
                               const std::string &domainName,
                               std::stop_token stop = {});

} // namespace vqt
