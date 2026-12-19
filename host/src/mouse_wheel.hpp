#pragma once

#include <algorithm>

namespace vqt {

class MouseWheelAccumulator {
public:
  // Keep the gain remainder even when a device accepts 1/120 detents.
  // Limit pathological input to the D-Bus bound of 64 detents per sample.
  int consume(int angleDelta, double gain, bool highResolution = false) noexcept {
    const int unit = highResolution ? 1 : 120;
    const double scaled = static_cast<double>(angleDelta) * gain + remainder_;
    const double bounded = std::clamp(scaled, -7680.0, 7680.0);
    const auto steps = static_cast<int>(bounded / unit);
    remainder_ = bounded - steps * unit;
    return steps;
  }

private:
  double remainder_ = 0.0;
};

} // namespace vqt
