#include "input/ptp_model.hpp"

#include <algorithm>
#include <cmath>

namespace vqt::ptp {
namespace {

bool isFinitePair(float a, float b) {
    return std::isfinite(a) && std::isfinite(b);
}

} // namespace

PtpContactModel::PtpContactModel(ModelConfig config) : config_(config) {}

bool PtpContactModel::active() const noexcept {
    return std::holds_alternative<Panning>(state_) ||
           std::holds_alternative<Pinching>(state_);
}

bool PtpContactModel::armed() const noexcept {
    return std::holds_alternative<ArmedPinch>(state_);
}

std::pair<std::uint8_t, std::uint8_t>
PtpContactModel::allocateContactPair() noexcept {
    const std::uint8_t id0 = static_cast<std::uint8_t>(nextPairBase_ & 0x0FU);
    const std::uint8_t id1 = static_cast<std::uint8_t>((id0 + 1U) & 0x0FU);
    nextPairBase_ = static_cast<std::uint8_t>((nextPairBase_ + 2U) & 0x0FU);
    return {id0, id1};
}

std::uint16_t
PtpContactModel::nextScanTime(std::uint64_t timestampNs) noexcept {
    std::uint64_t tick = timestampNs / 100'000ULL;
    if (hasLastScanTime_ && tick <= lastScanTick_) {
        tick = lastScanTick_ + 1U;
    }
    hasLastScanTime_ = true;
    lastScanTick_ = tick;
    return static_cast<std::uint16_t>(tick & 0xFFFFULL);
}

std::uint16_t PtpContactModel::toLogicalX(float xMm) const noexcept {
    const float clamped = std::clamp(xMm, 0.0F, config_.widthMm);
    const long units = std::lround(
        static_cast<double>(clamped) * static_cast<double>(config_.maxX) /
        static_cast<double>(config_.widthMm));
    return static_cast<std::uint16_t>(
        std::clamp(units, 0L, static_cast<long>(config_.maxX)));
}

std::uint16_t PtpContactModel::toLogicalY(float yMm) const noexcept {
    const float clamped = std::clamp(yMm, 0.0F, config_.heightMm);
    const long units = std::lround(
        static_cast<double>(clamped) * static_cast<double>(config_.maxY) /
        static_cast<double>(config_.heightMm));
    return static_cast<std::uint16_t>(
        std::clamp(units, 0L, static_cast<long>(config_.maxY)));
}

std::uint16_t PtpContactModel::panRadiusLogical() const noexcept {
    const long units = std::lround(
        static_cast<double>(config_.panRadiusMm) *
        static_cast<double>(config_.maxX) /
        static_cast<double>(config_.widthMm));
    const long halfMax = static_cast<long>(config_.maxX / 2U);
    return static_cast<std::uint16_t>(std::clamp(units, 1L, halfMax));
}

Frame PtpContactModel::buildPanFrame(
    const Panning& pan,
    bool confidence,
    bool tipSwitch,
    std::uint64_t timestampNs) {
    // Quantize center and apply fixed integer radius so x1 - x0 is invariant.
    const std::uint16_t rUnits = panRadiusLogical();
    const std::uint16_t centerX = std::clamp(
        toLogicalX(pan.cxMm),
        rUnits,
        static_cast<std::uint16_t>(config_.maxX - rUnits));
    const std::uint16_t y = toLogicalY(pan.cyMm);

    Frame frame{};
    frame.contactCount = 2;
    frame.buttons = 0;
    frame.frameFlags = FlagHostScanTimeValid;
    frame.scanTime100us = nextScanTime(timestampNs);
    frame.contacts[0] = Contact{
        .confidence = confidence,
        .tipSwitch = tipSwitch,
        .id = pan.id0,
        .x = static_cast<std::uint16_t>(centerX - rUnits),
        .y = y,
    };
    frame.contacts[1] = Contact{
        .confidence = confidence,
        .tipSwitch = tipSwitch,
        .id = pan.id1,
        .x = static_cast<std::uint16_t>(centerX + rUnits),
        .y = y,
    };
    return frame;
}

Frame PtpContactModel::buildPinchFrame(
    const Pinching& pinch,
    bool confidence,
    bool tipSwitch,
    std::uint64_t timestampNs) {
    const std::uint16_t x0 = toLogicalX(pinch.cxMm - pinch.radiusMm);
    const std::uint16_t x1 = toLogicalX(pinch.cxMm + pinch.radiusMm);
    const std::uint16_t y = toLogicalY(pinch.cyMm);

    Frame frame{};
    frame.contactCount = 2;
    frame.buttons = 0;
    frame.frameFlags = FlagHostScanTimeValid;
    frame.scanTime100us = nextScanTime(timestampNs);
    frame.contacts[0] = Contact{
        .confidence = confidence,
        .tipSwitch = tipSwitch,
        .id = pinch.id0,
        .x = x0,
        .y = y,
    };
    frame.contacts[1] = Contact{
        .confidence = confidence,
        .tipSwitch = tipSwitch,
        .id = pinch.id1,
        .x = x1,
        .y = y,
    };
    return frame;
}

void PtpContactModel::appendCancelCurrent(
    std::vector<Frame>& out,
    std::uint64_t timestampNs) {
    if (const auto* pan = std::get_if<Panning>(&state_)) {
        out.push_back(buildPanFrame(*pan, false, true, timestampNs));
        out.push_back(buildPanFrame(*pan, false, false, timestampNs));
    } else if (const auto* pinch = std::get_if<Pinching>(&state_)) {
        out.push_back(buildPinchFrame(*pinch, false, true, timestampNs));
        out.push_back(buildPinchFrame(*pinch, false, false, timestampNs));
    }
    state_ = Idle{};
}

void PtpContactModel::appendFinishCurrent(
    std::vector<Frame>& out,
    std::uint64_t timestampNs) {
    if (const auto* pan = std::get_if<Panning>(&state_)) {
        if (pan->totalTravelMm >= config_.panTapSuppressMm) {
            out.push_back(buildPanFrame(*pan, true, false, timestampNs));
        } else {
            out.push_back(buildPanFrame(*pan, false, true, timestampNs));
            out.push_back(buildPanFrame(*pan, false, false, timestampNs));
        }
    } else if (const auto* pinch = std::get_if<Pinching>(&state_)) {
        const bool genuine =
            pinch->maxRadialChangeMm >= config_.pinchTapSuppressRadialMm ||
            pinch->totalTravelMm >= config_.pinchTapSuppressTravelMm;
        if (genuine) {
            out.push_back(buildPinchFrame(*pinch, true, false, timestampNs));
        } else {
            out.push_back(buildPinchFrame(*pinch, false, true, timestampNs));
            out.push_back(buildPinchFrame(*pinch, false, false, timestampNs));
        }
    }
    state_ = Idle{};
}

std::vector<Frame> PtpContactModel::onTouchpadScroll(
    float dxPx,
    float dyPx,
    bool isEnd,
    std::uint64_t timestampNs) {
    std::vector<Frame> out;
    if (!isFinitePair(dxPx, dyPx)) {
        appendCancelCurrent(out, timestampNs);
        return out;
    }

    const float sign = config_.invertScroll ? -1.0F : 1.0F;
    const float dxMm = sign * dxPx * config_.panGainMmPerPx;
    const float dyMm = sign * dyPx * config_.panGainMmPerPx;
    const bool hasDelta = dxMm != 0.0F || dyMm != 0.0F;

    if (isEnd && !std::holds_alternative<Panning>(state_)) {
        return out;
    }

    if (std::holds_alternative<Pinching>(state_)) {
        appendFinishCurrent(out, timestampNs);
    } else if (std::holds_alternative<ArmedPinch>(state_)) {
        state_ = Idle{};
    }

    const float minCx = config_.marginMm + config_.panRadiusMm;
    const float maxCx = config_.widthMm - config_.marginMm - config_.panRadiusMm;
    const float minCy = config_.marginMm;
    const float maxCy = config_.heightMm - config_.marginMm;
    const float centerX = config_.widthMm * 0.5F;
    const float centerY = config_.heightMm * 0.5F;

    if (std::holds_alternative<Idle>(state_)) {
        if (!hasDelta) {
            return out;
        }
        const auto [id0, id1] = allocateContactPair();
        Panning pan{id0, id1, centerX, centerY, 0.0F};
        out.push_back(buildPanFrame(pan, true, true, timestampNs));

        const float nextX = std::clamp(pan.cxMm + dxMm, minCx, maxCx);
        const float nextY = std::clamp(pan.cyMm + dyMm, minCy, maxCy);
        pan.totalTravelMm += std::hypot(nextX - pan.cxMm, nextY - pan.cyMm);
        pan.cxMm = nextX;
        pan.cyMm = nextY;
        out.push_back(buildPanFrame(pan, true, true, timestampNs));
        state_ = pan;
        return out;
    }

    auto& pan = std::get<Panning>(state_);
    if (hasDelta) {
        const float targetX = pan.cxMm + dxMm;
        const float targetY = pan.cyMm + dyMm;
        const bool hitEdge =
            targetX < minCx || targetX > maxCx ||
            targetY < minCy || targetY > maxCy;
        if (hitEdge) {
            if (!isEnd) {
                // Re-center via a fresh contact pair so continuous scrolling
                // does not stall at the virtual surface border.
                appendFinishCurrent(out, timestampNs);
                const auto [id0, id1] = allocateContactPair();
                Panning fresh{id0, id1, centerX, centerY, config_.panTapSuppressMm};
                out.push_back(buildPanFrame(fresh, true, true, timestampNs));
                state_ = fresh;
            }
        } else {
            pan.totalTravelMm += std::hypot(dxMm, dyMm);
            pan.cxMm = targetX;
            pan.cyMm = targetY;
            out.push_back(buildPanFrame(pan, true, true, timestampNs));
        }
    }

    if (isEnd) {
        appendFinishCurrent(out, timestampNs);
    }

    return out;
}

std::vector<Frame> PtpContactModel::onPinchBegin(std::uint64_t timestampNs) {
    std::vector<Frame> out;
    if (std::holds_alternative<Panning>(state_) ||
        std::holds_alternative<Pinching>(state_)) {
        appendFinishCurrent(out, timestampNs);
    }
    state_ = ArmedPinch{};
    return out;
}

std::vector<Frame> PtpContactModel::onPinchUpdate(
    float scaleDelta,
    float dxPx,
    float dyPx,
    std::uint64_t timestampNs) {
    std::vector<Frame> out;
    if (!std::isfinite(scaleDelta) || !isFinitePair(dxPx, dyPx)) {
        appendCancelCurrent(out, timestampNs);
        return out;
    }

    const float factor = 1.0F + scaleDelta;
    if (!std::isfinite(factor) || factor <= 0.0F) {
        appendCancelCurrent(out, timestampNs);
        return out;
    }

    const float dxMm = dxPx * config_.pinchTranslationGainMmPerPx;
    const float dyMm = dyPx * config_.pinchTranslationGainMmPerPx;
    const bool hasChange = scaleDelta != 0.0F || dxMm != 0.0F || dyMm != 0.0F;

    if (std::holds_alternative<Panning>(state_)) {
        appendFinishCurrent(out, timestampNs);
    }

    if (std::holds_alternative<Idle>(state_) ||
        std::holds_alternative<ArmedPinch>(state_)) {
        if (!hasChange) {
            return out;
        }
        const auto [id0, id1] = allocateContactPair();
        Pinching pinch{
            .id0 = id0,
            .id1 = id1,
            .cxMm = config_.widthMm * 0.5F,
            .cyMm = config_.heightMm * 0.5F,
            .scale = 1.0F,
            .radiusMm = config_.pinchInitialRadiusMm,
            .maxRadialChangeMm = 0.0F,
            .totalTravelMm = 0.0F,
        };
        out.push_back(buildPinchFrame(pinch, true, true, timestampNs));
        state_ = pinch;
    }

    auto& pinch = std::get<Pinching>(state_);
    pinch.scale = std::clamp(
        pinch.scale * factor,
        config_.pinchMinRadiusMm / config_.pinchInitialRadiusMm,
        config_.pinchMaxRadiusMm / config_.pinchInitialRadiusMm);
    pinch.radiusMm = std::clamp(
        config_.pinchInitialRadiusMm * pinch.scale,
        config_.pinchMinRadiusMm,
        config_.pinchMaxRadiusMm);
    pinch.maxRadialChangeMm = std::max(
        pinch.maxRadialChangeMm,
        std::abs(pinch.radiusMm - config_.pinchInitialRadiusMm));

    const float minCx = config_.marginMm + pinch.radiusMm;
    const float maxCx = config_.widthMm - config_.marginMm - pinch.radiusMm;
    const float minCy = config_.marginMm;
    const float maxCy = config_.heightMm - config_.marginMm;

    const float nextX = std::clamp(pinch.cxMm + dxMm, minCx, maxCx);
    const float nextY = std::clamp(pinch.cyMm + dyMm, minCy, maxCy);
    pinch.totalTravelMm += std::hypot(nextX - pinch.cxMm, nextY - pinch.cyMm);
    pinch.cxMm = nextX;
    pinch.cyMm = nextY;

    out.push_back(buildPinchFrame(pinch, true, true, timestampNs));
    return out;
}

std::vector<Frame> PtpContactModel::onPinchRotate(std::uint64_t) {
    return {};
}

std::vector<Frame> PtpContactModel::onPinchEnd(std::uint64_t timestampNs) {
    std::vector<Frame> out;
    if (std::holds_alternative<ArmedPinch>(state_)) {
        state_ = Idle{};
        return out;
    }
    if (std::holds_alternative<Pinching>(state_)) {
        appendFinishCurrent(out, timestampNs);
    }
    return out;
}

std::vector<Frame> PtpContactModel::onKeepalive(std::uint64_t timestampNs) {
    std::vector<Frame> out;
    if (const auto* pan = std::get_if<Panning>(&state_)) {
        out.push_back(buildPanFrame(*pan, true, true, timestampNs));
    } else if (const auto* pinch = std::get_if<Pinching>(&state_)) {
        out.push_back(buildPinchFrame(*pinch, true, true, timestampNs));
    }
    return out;
}

std::vector<Frame> PtpContactModel::onCancel(std::uint64_t timestampNs) {
    std::vector<Frame> out;
    appendCancelCurrent(out, timestampNs);
    return out;
}

} // namespace vqt::ptp
