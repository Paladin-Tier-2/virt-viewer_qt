#pragma once

#include "unique_fd.hpp"

#include <QObject>
#include <QSocketNotifier>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <sys/timerfd.h>
#include <unistd.h>

namespace vqt {

// Stay faster than 240 Hz (4.167 ms) so resampled ticks never drift behind
// guest VSync, yet > 4.000 ms so legacy poll-interval-ms=4 VMs never back up.
inline std::uint64_t resamplePeriodForRefreshMilliHz(std::uint32_t refreshMilliHz) noexcept {
    constexpr std::uint64_t MinResamplePeriodNs = 4'050'000ULL;
    if (refreshMilliHz == 0) {
        return 0;
    }
    const std::uint64_t frameNs = 1'000'000'000'000ULL / refreshMilliHz;
    return std::max<std::uint64_t>(MinResamplePeriodNs, frameNs * 98 / 100);
}

// Sub-millisecond periodic timerfd owned by a QObject (moveToThread-safe when idle).
class ResampleTimer final : public QObject {
  public:
    explicit ResampleTimer(QObject *parent = nullptr) : QObject(parent) {
        fd_.reset(::timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC));
        if (!fd_) {
            return;
        }
        notifier_ = new QSocketNotifier(fd_.get(), QSocketNotifier::Read, this);
        notifier_->setEnabled(false);
        connect(notifier_, &QSocketNotifier::activated, this, [this] {
            std::uint64_t expirations = 0;
            while (::read(fd_.get(), &expirations, sizeof(expirations)) > 0) {
            }
            if (callback_) {
                callback_();
            }
        });
    }

    ~ResampleTimer() override {
        if (notifier_) {
            notifier_->setEnabled(false);
        }
        fd_.reset();
    }

    void setCallback(std::function<void()> callback) { callback_ = std::move(callback); }

    bool isRunning() const noexcept { return armed_; }

    void stop() { setRunning(false, 0); }

    void setRunning(bool want, std::uint64_t periodNs) {
        if (!fd_ || !notifier_) {
            return;
        }
        const bool run = want && periodNs > 0;
        if (run == armed_ && (!run || armedPeriodNs_ == periodNs)) {
            return;
        }
        itimerspec spec{};
        if (run) {
            spec.it_value.tv_sec  = static_cast<time_t>(periodNs / 1'000'000'000ULL);
            spec.it_value.tv_nsec = static_cast<long>(periodNs % 1'000'000'000ULL);
            spec.it_interval      = spec.it_value;
            armedPeriodNs_        = periodNs;
        } else {
            armedPeriodNs_ = 0;
        }
        if (::timerfd_settime(fd_.get(), 0, &spec, nullptr) == 0) {
            armed_ = run;
            notifier_->setEnabled(run);
        } else {
            armed_         = false;
            armedPeriodNs_ = 0;
            notifier_->setEnabled(false);
        }
    }

  private:
    UniqueFd fd_;
    QSocketNotifier *notifier_ = nullptr;
    std::function<void()> callback_;
    std::uint64_t armedPeriodNs_ = 0;
    bool armed_                  = false;
};

} // namespace vqt
