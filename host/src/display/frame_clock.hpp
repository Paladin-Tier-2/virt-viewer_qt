#pragma once

#include <algorithm>
#include <cstdint>

namespace vqt {

// Times are monotonic microseconds. Learn which partial captures arrive in
// clusters without imposing a timer on isolated updates or single full frames.
class FrameClock {
  public:
    void presented(std::int64_t time, std::int64_t refresh) {
        if (time <= last_) return;
        if (period_ != refresh) resetBurst();
        last_   = time;
        period_ = refresh >= MinRefreshPeriodUs && refresh <= MaxRefreshPeriodUs ? refresh : 0;
    }

    int waitMs(std::int64_t now, bool partial) {
        if (!partial || !period_ || now < last_ - ClockToleranceUs ||
            now - last_ >= StaleRefreshPeriods * period_) {
            resetBurst();
            return 0;
        }

        const auto gap = now - previous_;
        if (!previous_ || gap > BurstResetGapUs) resetBurst();
        previous_ = now;
        if (gap > 0 && gap <= std::min(MaxClusterGapUs, period_ / 2)) {
            if (!clustered_) evidence_ = std::min(evidence_ + 1, MaxClusterEvidence);
            clustered_ = true;
            return 0;
        }
        if (!clustered_ && evidence_) --evidence_;
        clustered_ = false;
        // Keep the timeout constant across refresh boundaries. Alternating
        // between immediate and deferred paints creates uneven source spacing.
        return evidence_ >= MinClusterEvidence ? CaptureDelayMs : 0;
    }

  private:
    static constexpr std::int64_t MinRefreshPeriodUs = 2000;
    static constexpr std::int64_t MaxRefreshPeriodUs = 50000;
    static constexpr std::int64_t ClockToleranceUs   = 1000;
    static constexpr int StaleRefreshPeriods         = 5;
    static constexpr std::int64_t BurstResetGapUs    = 50000;
    static constexpr std::int64_t MaxClusterGapUs    = 2000;
    static constexpr int MaxClusterEvidence          = 4;
    static constexpr int MinClusterEvidence          = 2;
    static constexpr int CaptureDelayMs              = 1;

    void resetBurst() {
        previous_  = 0;
        clustered_ = false;
        evidence_  = 0;
    }

    std::int64_t last_     = 0;
    std::int64_t period_   = 0;
    std::int64_t previous_ = 0;
    int evidence_          = 0;
    bool clustered_        = false;
};

} // namespace vqt
