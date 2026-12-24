#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

namespace vqt {

// Keep a bounded history of actual presentation intervals. Multiple callbacks
// can refer to the same compositor refresh, which counts as one visible frame.
class FrameHistory {
  public:
    static constexpr int Capacity = 100;
    static constexpr std::int64_t IdleUs = 500000;

    void record(std::int64_t timeUs, std::int64_t periodUs) {
        if (timeUs <= lastUs_) return;
        const auto gap = timeUs - lastUs_;
        if (gap >= IdleUs || periodUs != periodUs_) clear();
        periodUs_ = periodUs;
        if (lastUs_) {
            intervals_[next_] = gap;
            next_ = (next_ + 1) % Capacity;
            count_ = std::min(count_ + 1, Capacity);
        }
        lastUs_ = timeUs;
    }

    void clear() {
        next_ = count_ = 0;
        lastUs_ = 0;
    }

    int size() const { return count_; }
    std::int64_t periodUs() const { return periodUs_; }
    std::int64_t intervalUs(int i) const {
        return intervals_[(next_ + Capacity - count_ + i) % Capacity];
    }

    struct Stats {
        double fps;
        double meanMs;
        double worstMs;
    };

    Stats stats() const {
        if (!count_) return {};
        std::int64_t total = 0, worst = 0;
        for (int i = 0; i < count_; ++i) {
            const auto dt = intervalUs(i);
            total += dt;
            worst = std::max(worst, dt);
        }
        return {1000000.0 * count_ / total, total / (1000.0 * count_), worst / 1000.0};
    }

  private:
    std::array<std::int64_t, Capacity> intervals_{};
    std::int64_t lastUs_ = 0, periodUs_ = 0;
    int next_ = 0, count_ = 0;
};

} // namespace vqt
