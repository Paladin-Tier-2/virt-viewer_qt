#pragma once

#include <QByteArray>
#include <cmath>
#include <cstdint>
#include <optional>

namespace vqt {

// UIInfo uses milliHertz, while Yttrium exposes whole-Hz Windows modes.
// Keep fractional host timings such as 59.94 and 239.91 on the wire.
inline std::optional<std::uint32_t> refreshMilliHz(const QByteArray &setting, double screenHz) {
    const auto value = setting.trimmed();
    const bool automatic = value.isEmpty() || value == "auto";
    const double hz = automatic ? screenHz : value.toDouble();
    if (!std::isfinite(hz) || hz < 59.5 || hz >= 240.5)
        return std::nullopt;
    return static_cast<std::uint32_t>(std::lround(hz * 1000.0));
}

} // namespace vqt
