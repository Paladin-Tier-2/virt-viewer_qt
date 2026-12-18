#pragma once

#include "unique_fd.hpp"

#include <string>

namespace vqt {

UniqueFd openLibvirtGraphicsFd(const std::string &uri,
                               const std::string &domainName);

} // namespace vqt
