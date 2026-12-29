#include "input/pointer_resampler.hpp"

#include <algorithm>
#include <cmath>

namespace vqt {
namespace {

constexpr std::uint64_t PeriodMarginNs      = 500'000ULL;
constexpr std::uint64_t MaxSampleIntervalNs = 25'000'000ULL;
constexpr std::uint64_t IdleResetNs         = 100'000'000ULL;
constexpr std::uint64_t MaxResampleDelayNs  = 16'000'000ULL;
constexpr std::size_t MaxBufferedSamples    = 16;

bool samePoint(PointerPoint a, PointerPoint b) noexcept {
    return std::abs(a.x - b.x) < 1e-6 && std::abs(a.y - b.y) < 1e-6;
}

} // namespace

void PointerResampler::setOutputPeriodNs(std::uint64_t periodNs) noexcept {
    outputPeriodNs_ = periodNs;
    if (!resamplingEnabled()) {
        caughtUp_ = true;
    }
}

bool PointerResampler::resamplingEnabled() const noexcept {
    return outputPeriodNs_ > 0 && outputPeriodNs_ < MaxResampleDelayNs &&
           inputPeriodNs_ > outputPeriodNs_ + PeriodMarginNs;
}

std::uint64_t PointerResampler::resampleDelayNs() const noexcept {
    const std::uint64_t delay = inputPeriodNs_ + inputPeriodNs_ / 4ULL;
    return std::clamp(delay, outputPeriodNs_, std::max(outputPeriodNs_, MaxResampleDelayNs));
}

bool PointerResampler::needsTick() const noexcept {
    return resamplingEnabled() && !caughtUp_ && !samples_.empty();
}

PointerPoint PointerResampler::interpolateAt(std::uint64_t evalNs) const noexcept {
    if (samples_.size() == 1 || evalNs <= samples_.front().timeNs) {
        return samples_.front().pos;
    }
    if (evalNs >= samples_.back().timeNs) {
        return samples_.back().pos;
    }
    for (std::size_t i = 0; i + 1 < samples_.size(); ++i) {
        const auto &a = samples_[i];
        const auto &b = samples_[i + 1];
        if (evalNs <= b.timeNs) {
            const std::uint64_t span = b.timeNs - a.timeNs;
            if (span == 0) {
                return b.pos;
            }
            const double u = static_cast<double>(evalNs - a.timeNs) / static_cast<double>(span);
            return {a.pos.x + (b.pos.x - a.pos.x) * u, a.pos.y + (b.pos.y - a.pos.y) * u};
        }
    }
    return samples_.back().pos;
}

std::optional<PointerPoint> PointerResampler::onMove(double x, double y,
                                                     std::uint64_t timestampNs) {
    const PointerPoint next{x, y};
    if (samples_.empty() ||
        (timestampNs > samples_.back().timeNs && timestampNs - samples_.back().timeNs > IdleResetNs)) {
        inputPeriodNs_ = 0;
        fastStreak_    = 0;
        samples_       = {{timestampNs, next}};
        lastEmitted_   = next;
        caughtUp_      = true;
        return next;
    }

    const std::uint64_t prevNs = samples_.back().timeNs;
    const std::uint64_t dt     = timestampNs > prevNs ? timestampNs - prevNs : 0ULL;

    if (outputPeriodNs_ > 0 && dt > 0 && dt <= outputPeriodNs_) {
        ++fastStreak_;
        if (fastStreak_ >= 2 || inputPeriodNs_ == 0) {
            inputPeriodNs_ = dt;
        }
    } else if (dt > outputPeriodNs_ && dt <= MaxSampleIntervalNs) {
        fastStreak_    = 0;
        inputPeriodNs_ = inputPeriodNs_ == 0 ? dt : (inputPeriodNs_ * 7ULL + dt) / 8ULL;
    }

    if (!resamplingEnabled()) {
        samples_     = {{timestampNs, next}};
        lastEmitted_ = next;
        caughtUp_    = true;
        return next;
    }

    if (samePoint(next, samples_.back().pos) && caughtUp_) {
        samples_ = {{timestampNs, next}};
        return std::nullopt;
    }

    if (dt > MaxSampleIntervalNs) {
        const std::uint64_t anchorNs =
            timestampNs > inputPeriodNs_ ? timestampNs - inputPeriodNs_ : 0ULL;
        samples_ = {{anchorNs, lastEmitted_}, {timestampNs, next}};
    } else {
        samples_.push_back({timestampNs, next});
        if (samples_.size() > MaxBufferedSamples) {
            samples_.erase(samples_.begin());
        }
    }
    caughtUp_ = false;
    return std::nullopt;
}

std::optional<PointerPoint> PointerResampler::onTick(std::uint64_t timestampNs) {
    if (!needsTick()) {
        return std::nullopt;
    }

    const std::uint64_t delay  = resampleDelayNs();
    const std::uint64_t evalNs = timestampNs > delay ? timestampNs - delay : 0ULL;
    if (evalNs <= samples_.front().timeNs) {
        return std::nullopt;
    }

    const PointerPoint pos = interpolateAt(evalNs);
    while (samples_.size() >= 2 && samples_[1].timeNs <= evalNs) {
        samples_.erase(samples_.begin());
    }
    if (evalNs >= samples_.back().timeNs) {
        caughtUp_ = true;
    }
    lastEmitted_ = pos;
    return pos;
}

void PointerResampler::snap(double x, double y, std::uint64_t timestampNs) {
    const PointerPoint pos{x, y};
    samples_     = {{timestampNs, pos}};
    lastEmitted_ = pos;
    caughtUp_    = true;
}

void PointerResampler::reset() noexcept {
    samples_.clear();
    inputPeriodNs_ = 0;
    fastStreak_    = 0;
    caughtUp_      = true;
}

} // namespace vqt
