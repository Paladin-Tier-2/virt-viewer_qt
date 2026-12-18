#pragma once

namespace vqt {

class MouseWheelAccumulator {
public:
  // Convert scaled Qt wheel angles to whole QEMU wheel detents.
  int consume(int angleDelta, double gain) noexcept {
    remainder_ += static_cast<double>(angleDelta) * gain;
    const auto steps = static_cast<int>(remainder_ / 120.0);
    remainder_ -= steps * 120.0;
    return steps;
  }

private:
  double remainder_ = 0.0;
};

} // namespace vqt
