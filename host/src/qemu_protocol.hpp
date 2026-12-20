#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>

namespace vqt::qemu {

enum class UiInfoApi { Legacy, SetUIInfo2, Apply };

UiInfoApi uiInfoApi(const char *xml);

struct ConsoleInfo {
  std::uint32_t id;
  std::string type;
};

std::optional<std::uint32_t>
firstGraphicConsole(std::span<const ConsoleInfo> consoles) noexcept;

bool introspectionHasMethodSignature(const char *xml, const char *interfaceName,
                                     const char *methodName,
                                     const char *inputSignature,
                                     const char *outputSignature);

} // namespace vqt::qemu
