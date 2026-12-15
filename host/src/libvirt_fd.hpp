#pragma once

#include <string>

namespace vqt {

int openLibvirtGraphicsFd(const std::string& uri, const std::string& domainName);

}
