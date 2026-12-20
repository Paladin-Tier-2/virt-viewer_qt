#pragma once

#include <algorithm>
#include <cstdint>

namespace vqt {

// Times are monotonic microseconds. Learn which partial captures arrive in
// clusters without imposing a timer on isolated updates or single full frames.
class FrameClock {
public:
  void presented(std::int64_t time, std::int64_t refresh) {
    if (time <= last_)
      return;
    if (period_ != refresh)
      resetBurst();
    last_ = time;
    period_ = refresh >= 2000 && refresh <= 50000 ? refresh : 0;
  }

  int waitMs(std::int64_t now, bool partial) {
    if (!partial || !period_ || now < last_ - 1000 ||
        now - last_ >= 5 * period_) {
      resetBurst();
      return 0;
    }

    const auto gap = now - previous_;
    if (!previous_ || gap > 50000)
      resetBurst();
    previous_ = now;
    if (gap > 0 && gap <= std::min<std::int64_t>(2000, period_ / 2)) {
      if (!clustered_)
        evidence_ = std::min(evidence_ + 1, 4);
      clustered_ = true;
      return 0;
    }
    if (!clustered_ && evidence_)
      --evidence_;
    clustered_ = false;
    // Keep the timeout constant across refresh boundaries. Alternating
    // between immediate and deferred paints creates uneven source spacing.
    return evidence_ >= 2 ? 1 : 0;
  }

private:
  void resetBurst() {
    previous_ = 0;
    clustered_ = false;
    evidence_ = 0;
  }

  std::int64_t last_ = 0;
  std::int64_t period_ = 0;
  std::int64_t previous_ = 0;
  int evidence_ = 0;
  bool clustered_ = false;
};

} // namespace vqt
