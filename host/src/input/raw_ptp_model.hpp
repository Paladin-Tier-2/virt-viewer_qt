#pragma once

#include "input/ptp_wire.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

namespace vqt::ptp {

struct RawPadGeometry {
    int minX              = 0;
    int maxX              = 1;
    int resX              = 0;
    int minY              = 0;
    int maxY              = 1;
    int resY              = 0;
    float ptpWidthMm      = 400.0F;
    float ptpHeightMm     = 300.0F;
    std::uint16_t ptpMaxX = DefaultMaxX;
    std::uint16_t ptpMaxY = DefaultMaxY;
    float tapSuppressMm   = 3.0F;
    bool invertScroll     = false;
};

struct RawSlot {
    bool active             = false;
    std::int32_t trackingId = -1;
    int x                   = 0;
    int y                   = 0;
};

using RawSlotSnapshot = std::array<RawSlot, MaxContacts>;

class RawPtpModel {
  public:
    explicit RawPtpModel(RawPadGeometry geometry);

    void setOutputPeriodNs(std::uint64_t periodNs) noexcept;

    std::uint64_t outputPeriodNs() const noexcept { return outputPeriodNs_; }

    bool needsResampleTick() const noexcept;

    std::vector<Frame> onSync(const RawSlotSnapshot &slots, bool targetActive,
                              std::uint64_t timestampNs);
    std::vector<Frame> onTick(std::uint64_t timestampNs);

    std::vector<Frame> onKeepalive(std::uint64_t timestampNs);
    std::vector<Frame> onCancel(std::uint64_t timestampNs);

    bool active() const noexcept { return active_.has_value(); }

    float totalTravelMm() const noexcept { return active_ ? active_->totalTravelMm : 0.0F; }

    const RawPadGeometry &geometry() const noexcept { return geometry_; }

  private:
    struct MappedContact {
        float xMm       = 0.0F;
        float yMm       = 0.0F;
        std::uint16_t x = 0;
        std::uint16_t y = 0;
    };

    struct Sample {
        std::uint64_t timeNs = 0;
        std::array<MappedContact, 2> contacts{};
    };

    struct ActiveGesture {
        std::array<std::int32_t, 2> trackingIds{-1, -1};
        std::array<std::uint8_t, 2> contactIds{0, 1};
        std::array<MappedContact, 2> contacts{};
        std::vector<Sample> samples;
        float totalTravelMm = 0.0F;
        bool emittedMoved   = false;
        bool caughtUp       = true;
    };

    MappedContact quantizeMm(float xMm, float yMm) const noexcept;
    MappedContact mapPoint(int rawX, int rawY) const noexcept;
    std::array<MappedContact, 2> interpolateAt(const std::vector<Sample> &samples,
                                               std::uint64_t evalNs) const noexcept;
    bool resamplingEnabled() const noexcept;
    std::uint64_t resampleDelayNs() const noexcept;
    Frame buildFrame(const ActiveGesture &gesture, bool confidence, bool tipSwitch,
                     std::uint64_t timestampNs);
    void appendCancel(std::vector<Frame> &out, std::uint64_t timestampNs);
    void appendFinish(std::vector<Frame> &out, std::uint64_t timestampNs);

    RawPadGeometry geometry_;
    float scaleX_                 = 1.0F;
    float scaleY_                 = 1.0F;
    float originXMm_              = 0.0F;
    float originYMm_              = 0.0F;
    std::uint64_t outputPeriodNs_ = 0;
    std::uint64_t inputPeriodNs_  = 0;

    std::optional<ActiveGesture> active_;
    bool suppressed_ = false;
    ContactSequence sequence_;
};

} // namespace vqt::ptp
