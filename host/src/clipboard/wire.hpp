#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <variant>
#include <vector>

namespace vqt::wire {

inline constexpr std::size_t HeaderSize     = 12;
inline constexpr std::size_t ControlSize    = 5;
inline constexpr std::size_t DataHeaderSize = 6;
inline constexpr std::size_t MaxTextBytes   = 4U * 1024U * 1024U;
inline constexpr std::size_t MaxPngBytes    = 16U * 1024U * 1024U;
inline constexpr std::size_t MaxHtmlBytes   = 16U * 1024U * 1024U;
inline constexpr std::size_t MaxImagePixels = 16U * 1024U * 1024U;
inline constexpr std::size_t MaxFrameSize   = HeaderSize + DataHeaderSize + MaxPngBytes;

inline constexpr std::uint32_t FeatureLazy   = 1U << 0;
inline constexpr std::uint32_t FeatureHtml   = 1U << 1;
inline constexpr std::uint32_t Features      = FeatureLazy | FeatureHtml;
inline constexpr std::uint8_t FormatText     = 1U << 0;
inline constexpr std::uint8_t FormatImagePng = 1U << 1;
inline constexpr std::uint8_t FormatHtml     = 1U << 2;
inline constexpr std::uint8_t LegacyFormats  = FormatText | FormatImagePng;
inline constexpr std::uint8_t FormatMask     = LegacyFormats | FormatHtml;

enum class DataStatus : std::uint8_t {
    Ok          = 0,
    Unavailable = 1,
};

struct ClipboardTextUtf8 {
    std::string text;

    friend bool operator==(const ClipboardTextUtf8 &, const ClipboardTextUtf8 &) = default;
};

struct ClipboardImagePng {
    std::vector<std::uint8_t> png;

    friend bool operator==(const ClipboardImagePng &, const ClipboardImagePng &) = default;
};

struct ClipboardCaps {
    std::uint32_t features = 0;
    bool ack               = false;

    friend bool operator==(const ClipboardCaps &, const ClipboardCaps &) = default;
};

struct ClipboardOffer {
    std::uint32_t generation = 0;
    std::uint8_t formats     = 0;

    friend bool operator==(const ClipboardOffer &, const ClipboardOffer &) = default;
};

struct ClipboardRequest {
    std::uint32_t generation = 0;
    std::uint8_t format      = 0;

    friend bool operator==(const ClipboardRequest &, const ClipboardRequest &) = default;
};

struct ClipboardData {
    std::uint32_t generation = 0;
    std::uint8_t format      = 0;
    DataStatus status        = DataStatus::Ok;
    std::vector<std::uint8_t> payload;

    friend bool operator==(const ClipboardData &, const ClipboardData &) = default;
};

using Message = std::variant<ClipboardTextUtf8, ClipboardImagePng, ClipboardCaps, ClipboardOffer,
                             ClipboardRequest, ClipboardData>;
using Bytes   = std::vector<std::uint8_t>;

enum class FrameError {
    NeedMoreData,
    BadMagic,
    UnsupportedVersion,
    UnknownMessageType,
    NonZeroFlags,
    PayloadTooLarge,
    InvalidUtf8,
    InvalidPng,
    InvalidPayload,
};

struct DecodedFrame {
    Message message;
    std::size_t bytesConsumed;
};

using EncodeResult = std::variant<Bytes, FrameError>;
using DecodeResult = std::variant<DecodedFrame, FrameError>;

bool isValidUtf8(std::span<const std::uint8_t> bytes) noexcept;
bool hasPngSignature(std::span<const std::uint8_t> bytes) noexcept;

EncodeResult encodeFrame(const Message &message);
DecodeResult decodeFrame(std::span<const std::uint8_t> bytes);

} // namespace vqt::wire
