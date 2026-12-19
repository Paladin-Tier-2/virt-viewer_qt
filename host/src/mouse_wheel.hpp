#pragma once

#include <algorithm>
#include <array>
#include <numeric>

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

// Spread a single mechanical click across at most three future ticks.
// Overlapping clicks share those ticks, so the queue cannot grow with speed.
class WheelPulse {
public:
  bool reverses(int y) const noexcept {
    return pending_[0] && (pending_[0] < 0) != (y < 0);
  }
  bool empty() const noexcept { return pending_[0] == 0; }

  int start(int y, bool fine) noexcept {
    const int part = y / (fine ? 4 : 2);
    pending_[0] += part;
    if (fine) {
      pending_[1] += part;
      pending_[2] += part;
    }
    return part;
  }
  int tick() noexcept {
    const auto next = pending_[0];
    pending_ = {pending_[1], pending_[2], 0};
    return next;
  }
  int drain() noexcept {
    const auto total = std::accumulate(pending_.begin(), pending_.end(), 0);
    pending_ = {};
    return total;
  }

private:
  std::array<int, 3> pending_{};
};

} // namespace vqt
