#include "input/raw_ptp_model.hpp"

#include <algorithm>
#include <cmath>

namespace vqt::ptp {
namespace {

constexpr float DefaultPadWidthMm           = 100.0F;
constexpr float DefaultPadHeightMm          = 65.0F;
constexpr float MarginMm                    = 6.0F;
constexpr std::uint64_t MinSampleIntervalNs = 1'000'000ULL;
constexpr std::uint64_t MaxSampleIntervalNs = 25'000'000ULL;
constexpr std::uint64_t MaxResampleDelayNs  = 16'000'000ULL;
constexpr std::size_t MaxBufferedSamples    = 16;

} // namespace

RawPtpModel::RawPtpModel(RawPadGeometry geometry) : geometry_(geometry) {
    const float spanX = static_cast<float>(std::max(1, geometry_.maxX - geometry_.minX));
    const float spanY = static_cast<float>(std::max(1, geometry_.maxY - geometry_.minY));
    const float padWidthMm =
        geometry_.resX > 0 ? spanX / static_cast<float>(geometry_.resX) : DefaultPadWidthMm;
    const float padHeightMm =
        geometry_.resY > 0 ? spanY / static_cast<float>(geometry_.resY) : DefaultPadHeightMm;

    const float usableW = std::max(1.0F, geometry_.ptpWidthMm - 2.0F * MarginMm);
    const float usableH = std::max(1.0F, geometry_.ptpHeightMm - 2.0F * MarginMm);
    const float fit     = std::min({1.0F, usableW / padWidthMm, usableH / padHeightMm});

    const float mappedW = padWidthMm * fit;
    const float mappedH = padHeightMm * fit;
    scaleX_             = mappedW / spanX;
    scaleY_             = mappedH / spanY;
    originXMm_          = (geometry_.ptpWidthMm - mappedW) * 0.5F;
    originYMm_          = (geometry_.ptpHeightMm - mappedH) * 0.5F;
}

void RawPtpModel::setOutputPeriodNs(std::uint64_t periodNs) noexcept {
    outputPeriodNs_ = periodNs;
}

bool RawPtpModel::resamplingEnabled() const noexcept {
    return outputPeriodNs_ > 0 && outputPeriodNs_ < MaxResampleDelayNs &&
           inputPeriodNs_ > outputPeriodNs_;
}

std::uint64_t RawPtpModel::resampleDelayNs() const noexcept {
    // Cover normal 1-interval hardware jitter (+25%) without extrapolating.
    const std::uint64_t delay = inputPeriodNs_ + inputPeriodNs_ / 4ULL;
    return std::clamp(delay, outputPeriodNs_, std::max(outputPeriodNs_, MaxResampleDelayNs));
}

bool RawPtpModel::needsResampleTick() const noexcept {
    return active_ && resamplingEnabled() && !active_->caughtUp && !active_->samples.empty();
}

RawPtpModel::MappedContact RawPtpModel::quantizeMm(float xMm, float yMm) const noexcept {
    xMm = std::clamp(xMm, MarginMm, geometry_.ptpWidthMm - MarginMm);
    yMm = std::clamp(yMm, MarginMm, geometry_.ptpHeightMm - MarginMm);

    const long lx = std::lround(static_cast<double>(xMm) * static_cast<double>(geometry_.ptpMaxX) /
                                static_cast<double>(geometry_.ptpWidthMm));
    const long ly = std::lround(static_cast<double>(yMm) * static_cast<double>(geometry_.ptpMaxY) /
                                static_cast<double>(geometry_.ptpHeightMm));
    return MappedContact{
        .xMm = xMm,
        .yMm = yMm,
        .x   = static_cast<std::uint16_t>(std::clamp(lx, 0L, static_cast<long>(geometry_.ptpMaxX))),
        .y   = static_cast<std::uint16_t>(std::clamp(ly, 0L, static_cast<long>(geometry_.ptpMaxY))),
    };
}

RawPtpModel::MappedContact RawPtpModel::mapPoint(int rawX, int rawY) const noexcept {
    const float dx  = static_cast<float>(rawX - geometry_.minX) * scaleX_;
    const float dy  = static_cast<float>(rawY - geometry_.minY) * scaleY_;
    const float xMm = originXMm_ + dx;
    float yMm       = originYMm_ + dy;
    if (geometry_.invertScroll) {
        yMm = geometry_.ptpHeightMm - yMm;
    }
    return quantizeMm(xMm, yMm);
}

std::array<RawPtpModel::MappedContact, 2>
RawPtpModel::interpolateAt(const std::vector<Sample> &samples,
                           std::uint64_t evalNs) const noexcept {
    if (samples.size() == 1 || evalNs <= samples.front().timeNs) {
        return samples.front().contacts;
    }
    if (evalNs >= samples.back().timeNs) {
        return samples.back().contacts;
    }
    for (std::size_t i = 0; i + 1 < samples.size(); ++i) {
        const auto &a = samples[i];
        const auto &b = samples[i + 1];
        if (evalNs <= b.timeNs) {
            const std::uint64_t span = b.timeNs - a.timeNs;
            if (span == 0) {
                return b.contacts;
            }
            const float u = static_cast<float>(evalNs - a.timeNs) / static_cast<float>(span);
            return {
                quantizeMm(a.contacts[0].xMm + (b.contacts[0].xMm - a.contacts[0].xMm) * u,
                           a.contacts[0].yMm + (b.contacts[0].yMm - a.contacts[0].yMm) * u),
                quantizeMm(a.contacts[1].xMm + (b.contacts[1].xMm - a.contacts[1].xMm) * u,
                           a.contacts[1].yMm + (b.contacts[1].yMm - a.contacts[1].yMm) * u),
            };
        }
    }
    return samples.back().contacts;
}

Frame RawPtpModel::buildFrame(const ActiveGesture &gesture, bool confidence, bool tipSwitch,
                              std::uint64_t timestampNs) {
    Frame frame{};
    frame.contactCount  = 2;
    frame.buttons       = 0;
    frame.frameFlags    = FlagHostScanTimeValid;
    frame.scanTime100us = sequence_.scanTime(timestampNs);
    for (std::size_t i = 0; i < 2; ++i) {
        frame.contacts[i] = Contact{
            .confidence = confidence,
            .tipSwitch  = tipSwitch,
            .id         = gesture.contactIds[i],
            .x          = gesture.contacts[i].x,
            .y          = gesture.contacts[i].y,
        };
    }
    return frame;
}

void RawPtpModel::appendCancel(std::vector<Frame> &out, std::uint64_t timestampNs) {
    if (!active_) {
        return;
    }
    out.push_back(buildFrame(*active_, false, true, timestampNs));
    out.push_back(buildFrame(*active_, false, false, timestampNs));
    active_.reset();
}

void RawPtpModel::appendFinish(std::vector<Frame> &out, std::uint64_t timestampNs) {
    if (!active_) {
        return;
    }
    if (active_->totalTravelMm < geometry_.tapSuppressMm) {
        // Suppress brief 2-finger taps so KWin's right-click is not duplicated.
        out.push_back(buildFrame(*active_, false, true, timestampNs));
        out.push_back(buildFrame(*active_, false, false, timestampNs));
        active_.reset();
        return;
    }
    if (resamplingEnabled() && !active_->caughtUp && !active_->samples.empty()) {
        if (active_->emittedMoved) {
            // Advance along the delayed curve rather than jumping ahead to the
            // latest raw point, which would spike Windows' lift inertia speed.
            const std::uint64_t delay  = resampleDelayNs();
            const std::uint64_t evalNs = timestampNs > delay ? timestampNs - delay : 0ULL;
            active_->contacts          = interpolateAt(active_->samples, evalNs);
            out.push_back(buildFrame(*active_, true, false, timestampNs));
        } else {
            active_->contacts = active_->samples.back().contacts;
            out.push_back(buildFrame(*active_, true, true, timestampNs));
            out.push_back(buildFrame(*active_, true, false, timestampNs));
        }
    } else {
        out.push_back(buildFrame(*active_, true, false, timestampNs));
    }
    active_.reset();
}

std::vector<Frame> RawPtpModel::onSync(const RawSlotSnapshot &slots, bool targetActive,
                                       std::uint64_t timestampNs) {
    std::vector<Frame> out;

    std::array<const RawSlot *, MaxContacts> down{};
    std::size_t downCount = 0;
    for (const auto &slot : slots) {
        if (slot.active && slot.trackingId >= 0) {
            down[downCount++] = &slot;
        }
    }

    if (downCount < 2) {
        suppressed_ = false;
        appendFinish(out, timestampNs);
        return out;
    }

    if (!targetActive || downCount > 2) {
        appendCancel(out, timestampNs);
        suppressed_ = true;
        return out;
    }

    if (suppressed_) {
        return out;
    }

    const RawSlot *s0 = down[0];
    const RawSlot *s1 = down[1];

    if (active_) {
        if (s0->trackingId == active_->trackingIds[1] &&
            s1->trackingId == active_->trackingIds[0]) {
            std::swap(s0, s1);
        }
        if (s0->trackingId == active_->trackingIds[0] &&
            s1->trackingId == active_->trackingIds[1]) {
            const auto next0   = mapPoint(s0->x, s0->y);
            const auto next1   = mapPoint(s1->x, s1->y);
            const auto prevRaw = active_->samples.back();
            const float move0  = std::hypot(next0.xMm - prevRaw.contacts[0].xMm,
                                            next0.yMm - prevRaw.contacts[0].yMm);
            const float move1  = std::hypot(next1.xMm - prevRaw.contacts[1].xMm,
                                            next1.yMm - prevRaw.contacts[1].yMm);
            active_->totalTravelMm += std::max(move0, move1);

            const std::uint64_t dt =
                timestampNs > prevRaw.timeNs ? timestampNs - prevRaw.timeNs : 0ULL;
            if (dt >= MinSampleIntervalNs && dt <= MaxSampleIntervalNs) {
                inputPeriodNs_ = inputPeriodNs_ == 0 ? dt : (inputPeriodNs_ * 7ULL + dt) / 8ULL;
            }

            const std::array<MappedContact, 2> nextContacts{next0, next1};
            if (!resamplingEnabled()) {
                active_->samples      = {{timestampNs, nextContacts}};
                active_->contacts     = nextContacts;
                active_->emittedMoved = true;
                active_->caughtUp     = true;
                out.push_back(buildFrame(*active_, true, true, timestampNs));
                return out;
            }

            const bool moved = next0.x != prevRaw.contacts[0].x ||
                               next0.y != prevRaw.contacts[0].y ||
                               next1.x != prevRaw.contacts[1].x || next1.y != prevRaw.contacts[1].y;
            if (!moved && active_->caughtUp) {
                active_->samples = {{timestampNs, nextContacts}};
                return out;
            }

            if (dt > MaxSampleIntervalNs) {
                // Re-anchor after a stationary hold so resumed motion interpolates
                // over one normal hardware interval instead of the idle pause.
                const std::uint64_t anchorNs =
                    timestampNs > inputPeriodNs_ ? timestampNs - inputPeriodNs_ : 0ULL;
                active_->samples = {{anchorNs, active_->contacts}, {timestampNs, nextContacts}};
            } else {
                active_->samples.push_back({timestampNs, nextContacts});
                if (active_->samples.size() > MaxBufferedSamples) {
                    active_->samples.erase(active_->samples.begin());
                }
            }
            active_->caughtUp = false;
            return out;
        }
        appendFinish(out, timestampNs);
    }

    const auto [id0, id1] = sequence_.allocatePair();
    const std::array<MappedContact, 2> initial{mapPoint(s0->x, s0->y), mapPoint(s1->x, s1->y)};
    active_ = ActiveGesture{
        .trackingIds   = {s0->trackingId, s1->trackingId},
        .contactIds    = {id0, id1},
        .contacts      = initial,
        .samples       = {{timestampNs, initial}},
        .totalTravelMm = 0.0F,
        .emittedMoved  = false,
        .caughtUp      = true,
    };
    out.push_back(buildFrame(*active_, true, true, timestampNs));
    return out;
}

std::vector<Frame> RawPtpModel::onTick(std::uint64_t timestampNs) {
    std::vector<Frame> out;
    if (!needsResampleTick()) {
        return out;
    }

    const std::uint64_t delay  = resampleDelayNs();
    const std::uint64_t evalNs = timestampNs > delay ? timestampNs - delay : 0ULL;
    auto &samples              = active_->samples;
    if (evalNs <= samples.front().timeNs) {
        return out;
    }

    active_->contacts     = interpolateAt(samples, evalNs);
    active_->emittedMoved = true;
    while (samples.size() >= 2 && samples[1].timeNs <= evalNs) {
        samples.erase(samples.begin());
    }
    if (evalNs >= samples.back().timeNs) {
        active_->caughtUp = true;
    }
    out.push_back(buildFrame(*active_, true, true, timestampNs));
    return out;
}

std::vector<Frame> RawPtpModel::onKeepalive(std::uint64_t timestampNs) {
    std::vector<Frame> out;
    if (active_) {
        out.push_back(buildFrame(*active_, true, true, timestampNs));
    }
    return out;
}

std::vector<Frame> RawPtpModel::onCancel(std::uint64_t timestampNs) {
    std::vector<Frame> out;
    // An explicitly cancelled pair must lift before it can start a new gesture.
    if (active_) {
        suppressed_ = true;
    }
    appendCancel(out, timestampNs);
    return out;
}

} // namespace vqt::ptp
