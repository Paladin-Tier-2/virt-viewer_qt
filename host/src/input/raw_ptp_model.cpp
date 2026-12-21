#include "input/raw_ptp_model.hpp"

#include <algorithm>
#include <cmath>

namespace vqt::ptp {
namespace {

constexpr float DefaultPadWidthMm = 100.0F;
constexpr float DefaultPadHeightMm = 65.0F;
constexpr float MarginMm = 6.0F;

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
    const float fit = std::min({1.0F, usableW / padWidthMm, usableH / padHeightMm});

    const float mappedW = padWidthMm * fit;
    const float mappedH = padHeightMm * fit;
    scaleX_ = mappedW / spanX;
    scaleY_ = mappedH / spanY;
    originXMm_ = (geometry_.ptpWidthMm - mappedW) * 0.5F;
    originYMm_ = (geometry_.ptpHeightMm - mappedH) * 0.5F;
}

std::pair<std::uint8_t, std::uint8_t> RawPtpModel::allocateContactPair() noexcept {
    const std::uint8_t id0 = static_cast<std::uint8_t>(nextPairBase_ & 0x0FU);
    const std::uint8_t id1 = static_cast<std::uint8_t>((id0 + 1U) & 0x0FU);
    nextPairBase_ = static_cast<std::uint8_t>((nextPairBase_ + 2U) & 0x0FU);
    return {id0, id1};
}

std::uint16_t RawPtpModel::nextScanTime(std::uint64_t timestampNs) noexcept {
    std::uint64_t tick = timestampNs / 100'000ULL;
    if (hasLastScanTime_ && tick <= lastScanTick_) {
        tick = lastScanTick_ + 1U;
    }
    hasLastScanTime_ = true;
    lastScanTick_ = tick;
    return static_cast<std::uint16_t>(tick & 0xFFFFULL);
}

RawPtpModel::MappedContact RawPtpModel::mapPoint(int rawX, int rawY) const noexcept {
    const float dx = static_cast<float>(rawX - geometry_.minX) * scaleX_;
    const float dy = static_cast<float>(rawY - geometry_.minY) * scaleY_;
    float xMm = originXMm_ + dx;
    float yMm = originYMm_ + dy;
    if (geometry_.invertScroll) {
        yMm = geometry_.ptpHeightMm - yMm;
    }
    xMm = std::clamp(xMm, MarginMm, geometry_.ptpWidthMm - MarginMm);
    yMm = std::clamp(yMm, MarginMm, geometry_.ptpHeightMm - MarginMm);

    const long lx = std::lround(
        static_cast<double>(xMm) * static_cast<double>(geometry_.ptpMaxX) /
        static_cast<double>(geometry_.ptpWidthMm));
    const long ly = std::lround(
        static_cast<double>(yMm) * static_cast<double>(geometry_.ptpMaxY) /
        static_cast<double>(geometry_.ptpHeightMm));
    return MappedContact{
        .xMm = xMm,
        .yMm = yMm,
        .x = static_cast<std::uint16_t>(
            std::clamp(lx, 0L, static_cast<long>(geometry_.ptpMaxX))),
        .y = static_cast<std::uint16_t>(
            std::clamp(ly, 0L, static_cast<long>(geometry_.ptpMaxY))),
    };
}

Frame RawPtpModel::buildFrame(
    const ActiveGesture &gesture,
    bool confidence,
    bool tipSwitch,
    std::uint64_t timestampNs) {
    Frame frame{};
    frame.contactCount = 2;
    frame.buttons = 0;
    frame.frameFlags = FlagHostScanTimeValid;
    frame.scanTime100us = nextScanTime(timestampNs);
    for (std::size_t i = 0; i < 2; ++i) {
        frame.contacts[i] = Contact{
            .confidence = confidence,
            .tipSwitch = tipSwitch,
            .id = gesture.contactIds[i],
            .x = gesture.contacts[i].x,
            .y = gesture.contacts[i].y,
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
    if (active_->totalTravelMm >= geometry_.tapSuppressMm) {
        out.push_back(buildFrame(*active_, true, false, timestampNs));
    } else {
        // Suppress brief 2-finger taps so KWin's right-click is not duplicated.
        out.push_back(buildFrame(*active_, false, true, timestampNs));
        out.push_back(buildFrame(*active_, false, false, timestampNs));
    }
    active_.reset();
}

std::vector<Frame> RawPtpModel::onSync(
    const RawSlotSnapshot &slots,
    bool targetActive,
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
            const auto next0 = mapPoint(s0->x, s0->y);
            const auto next1 = mapPoint(s1->x, s1->y);
            const float move0 = std::hypot(
                next0.xMm - active_->contacts[0].xMm,
                next0.yMm - active_->contacts[0].yMm);
            const float move1 = std::hypot(
                next1.xMm - active_->contacts[1].xMm,
                next1.yMm - active_->contacts[1].yMm);
            active_->totalTravelMm += std::max(move0, move1);
            active_->contacts[0] = next0;
            active_->contacts[1] = next1;
            out.push_back(buildFrame(*active_, true, true, timestampNs));
            return out;
        }
        appendFinish(out, timestampNs);
    }

    const auto [id0, id1] = allocateContactPair();
    active_ = ActiveGesture{
        .trackingIds = {s0->trackingId, s1->trackingId},
        .contactIds = {id0, id1},
        .contacts = {mapPoint(s0->x, s0->y), mapPoint(s1->x, s1->y)},
        .totalTravelMm = 0.0F,
    };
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
    appendCancel(out, timestampNs);
    return out;
}

} // namespace vqt::ptp
