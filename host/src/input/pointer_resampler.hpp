#pragma once

#include <cstdint>
#include <optional>
#include <vector>

namespace vqt {

struct PointerPoint {
    double x = 0.0;
    double y = 0.0;
};

// Smooths low-rate pointer devices (such as 143 Hz laptop touchpads) to high
// display refresh rates while keeping >=250 Hz mice at zero added latency.
class PointerResampler final {
  public:
    void setOutputPeriodNs(std::uint64_t periodNs) noexcept;
    std::uint64_t outputPeriodNs() const noexcept { return outputPeriodNs_; }
    bool needsTick() const noexcept;

    std::optional<PointerPoint> onMove(double x, double y, std::uint64_t timestampNs);
    std::optional<PointerPoint> onTick(std::uint64_t timestampNs);
    void snap(double x, double y, std::uint64_t timestampNs);
    void reset() noexcept;

  private:
    struct Sample {
        std::uint64_t timeNs = 0;
        PointerPoint pos{};
    };

    bool resamplingEnabled() const noexcept;
    std::uint64_t resampleDelayNs() const noexcept;
    PointerPoint interpolateAt(std::uint64_t evalNs) const noexcept;

    std::uint64_t outputPeriodNs_ = 0;
    std::uint64_t inputPeriodNs_  = 0;
    std::vector<Sample> samples_;
    PointerPoint lastEmitted_{};
    int fastStreak_ = 0;
    bool caughtUp_  = true;
};

} // namespace vqt
