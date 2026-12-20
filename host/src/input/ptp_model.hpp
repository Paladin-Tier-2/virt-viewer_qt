#pragma once

#include "input/ptp_wire.hpp"

#include <cstdint>
#include <utility>
#include <variant>
#include <vector>

namespace vqt::ptp {

struct ModelConfig {
    float widthMm = 400.0F;
    float heightMm = 300.0F;
    std::uint16_t maxX = DefaultMaxX;
    std::uint16_t maxY = DefaultMaxY;
    float marginMm = 6.0F;
    float panRadiusMm = 12.0F;
    float pinchInitialRadiusMm = 15.0F;
    float pinchMinRadiusMm = 5.0F;
    float pinchMaxRadiusMm = 52.0F;
    float panGainMmPerPx = 0.16F;
    float pinchTranslationGainMmPerPx = 0.16F;
    float panTapSuppressMm = 3.0F;
    float pinchTapSuppressRadialMm = 2.0F;
    float pinchTapSuppressTravelMm = 3.0F;
    bool invertScroll = false;
};

class PtpContactModel {
public:
    explicit PtpContactModel(ModelConfig config = {});

    std::vector<Frame> onTouchpadScroll(
        float dxPx,
        float dyPx,
        bool isEnd,
        std::uint64_t timestampNs);

    std::vector<Frame> onPinchBegin(std::uint64_t timestampNs);
    std::vector<Frame> onPinchUpdate(
        float scaleDelta,
        float dxPx,
        float dyPx,
        std::uint64_t timestampNs);
    std::vector<Frame> onPinchRotate(std::uint64_t timestampNs);
    std::vector<Frame> onPinchEnd(std::uint64_t timestampNs);

    std::vector<Frame> onKeepalive(std::uint64_t timestampNs);
    std::vector<Frame> onCancel(std::uint64_t timestampNs);

    bool active() const noexcept;
    bool armed() const noexcept;
    const ModelConfig& config() const noexcept { return config_; }

private:
    struct Idle {};
    struct ArmedPinch {};
    struct Panning {
        std::uint8_t id0;
        std::uint8_t id1;
        float cxMm;
        float cyMm;
        float totalTravelMm;
    };
    struct Pinching {
        std::uint8_t id0;
        std::uint8_t id1;
        float cxMm;
        float cyMm;
        float scale;
        float radiusMm;
        float maxRadialChangeMm;
        float totalTravelMm;
    };

    using State = std::variant<Idle, ArmedPinch, Panning, Pinching>;

    std::pair<std::uint8_t, std::uint8_t> allocateContactPair() noexcept;
    std::uint16_t nextScanTime(std::uint64_t timestampNs) noexcept;
    std::uint16_t toLogicalX(float xMm) const noexcept;
    std::uint16_t toLogicalY(float yMm) const noexcept;
    std::uint16_t panRadiusLogical() const noexcept;

    Frame buildPanFrame(
        const Panning& pan,
        bool confidence,
        bool tipSwitch,
        std::uint64_t timestampNs);
    Frame buildPinchFrame(
        const Pinching& pinch,
        bool confidence,
        bool tipSwitch,
        std::uint64_t timestampNs);

    void appendFinishCurrent(std::vector<Frame>& out, std::uint64_t timestampNs);
    void appendCancelCurrent(std::vector<Frame>& out, std::uint64_t timestampNs);

    ModelConfig config_;
    State state_ = Idle{};
    std::uint8_t nextPairBase_ = 0;
    bool hasLastScanTime_ = false;
    std::uint64_t lastScanTick_ = 0;
};

} // namespace vqt::ptp
