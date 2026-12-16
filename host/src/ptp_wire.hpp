#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <variant>

namespace vqt::ptp {

inline constexpr std::size_t FrameSize = 36;
inline constexpr std::uint8_t ProtocolVersion = 1;
inline constexpr std::uint8_t MaxContacts = 5;
inline constexpr std::uint8_t MaxContactId = 15;
inline constexpr std::uint16_t DefaultMaxX = 8000;
inline constexpr std::uint16_t DefaultMaxY = 6000;
inline constexpr std::uint8_t FlagHostScanTimeValid = 0x01;

struct Contact {
    bool confidence = false;
    bool tipSwitch = false;
    std::uint8_t id = 0;
    std::uint16_t x = 0;
    std::uint16_t y = 0;

    friend bool operator==(const Contact&, const Contact&) = default;
};

struct Frame {
    std::uint8_t contactCount = 0;
    std::uint8_t buttons = 0;
    std::uint8_t frameFlags = FlagHostScanTimeValid;
    std::uint16_t scanTime100us = 0;
    std::array<Contact, MaxContacts> contacts{};

    friend bool operator==(const Frame&, const Frame&) = default;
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

EncodeResult encodeFrame(
    const Frame& frame,
    std::uint16_t maxX = DefaultMaxX,
    std::uint16_t maxY = DefaultMaxY);

DecodeResult decodeFrame(
    std::span<const std::uint8_t> bytes,
    std::uint16_t maxX = DefaultMaxX,
    std::uint16_t maxY = DefaultMaxY);

} // namespace vqt::ptp
