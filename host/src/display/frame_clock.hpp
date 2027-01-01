#pragma once

#include <algorithm>
#include <cstdint>

namespace vqt {

enum class WaitKind : std::int64_t {
    None    = 0,
    Cluster = 1,
    Phase   = 2,
};

struct FrameWait {
    std::int64_t delayUs = 0;
    WaitKind kind        = WaitKind::None;
};

// Times are monotonic microseconds. Coalesces short partial-damage clusters and
// steers swaps out of the compositor's pre-VBlank cutoff using hysteresis so
// steady streams stay locked past VBlank without oscillating.
class FrameClock {
  public:
    void presented(std::int64_t time, std::int64_t refresh) {
        if (time <= last_) return;
        const auto validRefresh =
            refresh >= MinRefreshPeriodUs && refresh <= MaxRefreshPeriodUs ? refresh : 0;
        if (period_ != validRefresh) {
            resetBurst();
            resetPhase();
        }
        last_   = time;
        period_ = validRefresh;
    }

    void swapped(std::int64_t leadUs) {
        if (leadUs < MinSwapLeadUs || leadUs > MaxSwapLeadUs) return;
        swapLeadUs_ = (swapLeadUs_ * 7 + leadUs) / 8;
    }

    FrameWait wait(std::int64_t now, bool partial, bool phasePacing = true) {
        const auto clusterUs = clusterWaitUs(now, partial);
        const auto phaseUs   = phasePacing ? phaseWaitUs(now) : 0;
        if (phaseUs > 0 && phaseUs >= clusterUs) return {phaseUs, WaitKind::Phase};
        if (clusterUs > 0) return {clusterUs, WaitKind::Cluster};
        return {};
    }

    bool phaseShifted() const noexcept { return shifted_; }

    std::int64_t swapLeadUs() const noexcept { return swapLeadUs_; }

  private:
    static constexpr std::int64_t MinRefreshPeriodUs = 2000;
    static constexpr std::int64_t MaxRefreshPeriodUs = 50000;
    static constexpr std::int64_t ClockToleranceUs   = 1000;
    static constexpr int StaleRefreshPeriods         = 5;
    static constexpr std::int64_t BurstResetGapUs    = 50000;
    static constexpr std::int64_t MaxClusterGapUs    = 2000;
    static constexpr int MaxClusterEvidence          = 4;
    static constexpr int MinClusterEvidence          = 2;
    static constexpr std::int64_t CaptureDelayUs     = 1000;

    static constexpr std::int64_t StalePhaseUs      = 250000;
    static constexpr std::int64_t DefaultSwapLeadUs = 700;
    static constexpr std::int64_t MinSwapLeadUs     = 150;
    static constexpr std::int64_t MaxSwapLeadUs     = 2000;
    // KWin's 240 Hz composite cutoff spans ~0.5-1.25 ms before VBlank; enter
    // below 1.50 ms and require 2.25 ms clearance to unlatch across +/-0.25 ms jitter.
    static constexpr std::int64_t EnterDangerUs = 1500;
    static constexpr std::int64_t ExitSafeUs    = 2250;
    static constexpr std::int64_t PostVBlankUs  = 350;
    static constexpr std::int64_t WrapSafeUs    = 1200;
    static constexpr int EnterStreak            = 2;
    static constexpr int ExitStreak             = 4;

    std::int64_t clusterWaitUs(std::int64_t now, bool partial) {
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
        return evidence_ >= MinClusterEvidence ? CaptureDelayUs : 0;
    }

    std::int64_t phaseWaitUs(std::int64_t now) {
        if (!period_ || !last_ || now < last_ - ClockToleranceUs || now - last_ > StalePhaseUs) {
            resetPhase();
            return 0;
        }

        const auto enterUs    = std::min(EnterDangerUs, period_ * 36 / 100);
        const auto exitUs     = std::min(ExitSafeUs, period_ * 56 / 100);
        const auto postUs     = std::min(PostVBlankUs, period_ * 10 / 100);
        const auto wrapSafeUs = std::min(WrapSafeUs, period_ * 30 / 100);

        const auto predSwap     = now + swapLeadUs_;
        const auto phaseSinceVb = ((predSwap - last_) % period_ + period_) % period_;
        const auto remToVb      = period_ - phaseSinceVb;

        const auto sampleGap     = now - lastPhaseSample_;
        const bool distinctFrame = !lastPhaseSample_ || sampleGap < 0 || sampleGap >= period_ / 2;
        if (distinctFrame) lastPhaseSample_ = now;

        if (!shifted_) {
            if (remToVb < enterUs) {
                if (distinctFrame && ++dangerStreak_ >= EnterStreak) {
                    shifted_      = true;
                    dangerStreak_ = 0;
                    safeStreak_   = 0;
                }
            } else if (distinctFrame) {
                dangerStreak_ = 0;
            }
            if (!shifted_) return 0;
        } else {
            if (phaseSinceVb >= postUs && remToVb >= exitUs) {
                // Across a pause there's no previous frame competing for this VBlank.
                // Keep the latch near wraparound, where jitter can cross the cutoff again.
                const bool paused = sampleGap > std::max(BurstResetGapUs, 2 * period_);
                if (paused) safeStreak_ = 0;
                const bool safeRestart = paused && phaseSinceVb > wrapSafeUs;
                if (safeRestart || (distinctFrame && ++safeStreak_ >= ExitStreak)) {
                    shifted_    = false;
                    safeStreak_ = 0;
                    return 0;
                }
                // Only bypass the shift while still latched if the frame genuinely
                // wrapped past VBlank. Dropping delay to 0 on a single-frame jitter
                // across exitUs collapses it onto the previous shifted frame's VBlank.
                if (phaseSinceVb <= wrapSafeUs) return 0;
            } else if (distinctFrame) {
                safeStreak_ = 0;
            }
        }

        if (phaseSinceVb < postUs) return postUs - phaseSinceVb;
        return remToVb + postUs;
    }

    void resetBurst() {
        previous_  = 0;
        clustered_ = false;
        evidence_  = 0;
    }

    void resetPhase() {
        lastPhaseSample_ = 0;
        dangerStreak_    = 0;
        safeStreak_      = 0;
        shifted_         = false;
    }

    std::int64_t last_            = 0;
    std::int64_t period_          = 0;
    std::int64_t previous_        = 0;
    std::int64_t swapLeadUs_      = DefaultSwapLeadUs;
    std::int64_t lastPhaseSample_ = 0;
    int evidence_                 = 0;
    int dangerStreak_             = 0;
    int safeStreak_               = 0;
    bool clustered_               = false;
    bool shifted_                 = false;
};

} // namespace vqt
