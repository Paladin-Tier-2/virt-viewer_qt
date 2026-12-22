#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <variant>
#include <vector>

namespace vqt::wire {

inline constexpr std::size_t HeaderSize     = 12;
inline constexpr std::size_t MaxTextBytes   = 4U * 1024U * 1024U;
inline constexpr std::size_t MaxPngBytes    = 16U * 1024U * 1024U;
inline constexpr std::size_t MaxImagePixels = 16U * 1024U * 1024U;

struct ClipboardTextUtf8 {
    std::string text;

    friend bool operator==(const ClipboardTextUtf8 &, const ClipboardTextUtf8 &) = default;
};

struct ClipboardImagePng {
    std::vector<std::uint8_t> png;

    friend bool operator==(const ClipboardImagePng &, const ClipboardImagePng &) = default;
};

using Message = std::variant<ClipboardTextUtf8, ClipboardImagePng>;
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
};

struct DecodedFrame {
    Message message;
    std::size_t bytesConsumed;
};

using EncodeResult = std::variant<Bytes, FrameError>;
using DecodeResult = std::variant<DecodedFrame, FrameError>;

EncodeResult encodeFrame(const Message &message);
DecodeResult decodeFrame(std::span<const std::uint8_t> bytes);

} // namespace vqt::wire
