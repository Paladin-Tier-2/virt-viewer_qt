#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <variant>

namespace vqt::ptp {

inline constexpr std::size_t FrameSize              = 36;
inline constexpr std::uint8_t ProtocolVersion       = 1;
inline constexpr std::uint8_t MaxContacts           = 5;
inline constexpr std::uint8_t MaxContactId          = 15;
inline constexpr std::uint16_t DefaultMaxX          = 8000;
inline constexpr std::uint16_t DefaultMaxY          = 6000;
inline constexpr std::uint8_t FlagHostScanTimeValid = 0x01;

// Both PTP sources use the same four-bit contact IDs and 100 us scan clock.
class ContactSequence {
  public:
    std::pair<std::uint8_t, std::uint8_t> allocatePair() noexcept {
        const auto id0 = static_cast<std::uint8_t>(nextPairBase_ & MaxContactId);
        const auto id1 = static_cast<std::uint8_t>((id0 + 1U) & MaxContactId);
        nextPairBase_  = static_cast<std::uint8_t>((nextPairBase_ + 2U) & MaxContactId);
        return {id0, id1};
    }

    std::uint16_t scanTime(std::uint64_t timestampNs) noexcept {
        constexpr std::uint64_t ScanTimeUnitNs = 100'000ULL;
        std::uint64_t tick                     = timestampNs / ScanTimeUnitNs;
        if (hasLastScanTime_ && tick <= lastScanTick_) {
            tick = lastScanTick_ + 1U;
        }
        hasLastScanTime_ = true;
        lastScanTick_    = tick;
        return static_cast<std::uint16_t>(tick & 0xFFFFULL);
    }

  private:
    std::uint8_t nextPairBase_  = 0;
    bool hasLastScanTime_       = false;
    std::uint64_t lastScanTick_ = 0;
};

struct Contact {
    bool confidence = false;
    bool tipSwitch  = false;
    std::uint8_t id = 0;
    std::uint16_t x = 0;
    std::uint16_t y = 0;

    friend bool operator==(const Contact &, const Contact &) = default;
};

struct Frame {
    std::uint8_t contactCount   = 0;
    std::uint8_t buttons        = 0;
    std::uint8_t frameFlags     = FlagHostScanTimeValid;
    std::uint16_t scanTime100us = 0;
    std::array<Contact, MaxContacts> contacts{};

    friend bool operator==(const Frame &, const Frame &) = default;
};

using WireBytes = std::array<std::uint8_t, FrameSize>;

enum class WireError {
    NeedMoreData,
    BadMagic,
    UnsupportedVersion,
    InvalidContactCount,
    InvalidButtons,
    InvalidFrameFlags,
    InvalidContactFlags,
    InvalidContactId,
    CoordinateOutOfRange,
    NonZeroReserved,
};

using EncodeResult = std::variant<WireBytes, WireError>;
using DecodeResult = std::variant<Frame, WireError>;

EncodeResult encodeFrame(const Frame &frame, std::uint16_t maxX = DefaultMaxX,
                         std::uint16_t maxY = DefaultMaxY);

DecodeResult decodeFrame(std::span<const std::uint8_t> bytes, std::uint16_t maxX = DefaultMaxX,
                         std::uint16_t maxY = DefaultMaxY);

} // namespace vqt::ptp
