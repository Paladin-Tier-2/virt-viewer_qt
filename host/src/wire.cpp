#include "wire.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>

#include <type_traits>
#include <utility>

namespace vqt::wire {
namespace {

constexpr std::array<std::uint8_t, 4> Magic{'V', 'Q', 'T', '1'};
constexpr std::uint8_t Version = 1;
constexpr std::uint8_t TouchGestureType = 1;
constexpr std::uint8_t ClipboardTextType = 2;
constexpr std::uint8_t ClipboardImageType = 3;
constexpr std::array<std::uint8_t, 8> PngSignature{
    0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a,
};

struct EncodedPayload {
    std::uint8_t type;
    Bytes bytes;
};

using PayloadResult = std::variant<EncodedPayload, FrameError>;

void appendU16(Bytes& bytes, std::uint16_t value)
{
    bytes.push_back(static_cast<std::uint8_t>(value & 0xffU));
    bytes.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xffU));
}

void appendU32(Bytes& bytes, std::uint32_t value)
{
    for (unsigned shift = 0; shift < 32; shift += 8) {
        bytes.push_back(static_cast<std::uint8_t>((value >> shift) & 0xffU));
    }
}

std::uint16_t readU16(std::span<const std::uint8_t> bytes, std::size_t offset)
{
    return static_cast<std::uint16_t>(bytes[offset])
        | static_cast<std::uint16_t>(static_cast<std::uint16_t>(bytes[offset + 1]) << 8U);
}

std::uint32_t readU32(std::span<const std::uint8_t> bytes, std::size_t offset)
{
    std::uint32_t value = 0;
    for (unsigned index = 0; index < 4; ++index) {
        value |= static_cast<std::uint32_t>(bytes[offset + index]) << (index * 8U);
    }
    return value;
}

bool validPhase(std::uint8_t phase)
{
    return phase <= static_cast<std::uint8_t>(GesturePhase::Cancel);
}

bool validUtf8(std::span<const std::uint8_t> bytes)
{
    std::size_t index = 0;
    while (index < bytes.size()) {
        const std::uint8_t first = bytes[index];
        if (first <= 0x7fU) {
            ++index;
            continue;
        }

        std::size_t continuationCount = 0;
        std::uint32_t codePoint = 0;
        std::uint32_t minimum = 0;
        if (first >= 0xc2U && first <= 0xdfU) {
            continuationCount = 1;
            codePoint = first & 0x1fU;
            minimum = 0x80U;
        } else if (first >= 0xe0U && first <= 0xefU) {
            continuationCount = 2;
            codePoint = first & 0x0fU;
            minimum = 0x800U;
        } else if (first >= 0xf0U && first <= 0xf4U) {
            continuationCount = 3;
            codePoint = first & 0x07U;
            minimum = 0x10000U;
        } else {
            return false;
        }

        if (bytes.size() - index <= continuationCount) {
            return false;
        }

        for (std::size_t continuation = 1; continuation <= continuationCount; ++continuation) {
            const std::uint8_t byte = bytes[index + continuation];
            if ((byte & 0xc0U) != 0x80U) {
                return false;
            }
            codePoint = (codePoint << 6U) | (byte & 0x3fU);
        }

        if (codePoint < minimum || codePoint > 0x10ffffU
            || (codePoint >= 0xd800U && codePoint <= 0xdfffU)) {
            return false;
        }
        index += continuationCount + 1;
    }
    return true;
}

bool hasPngSignature(std::span<const std::uint8_t> bytes)
{
    return bytes.size() >= PngSignature.size()
        && std::equal(PngSignature.begin(), PngSignature.end(), bytes.begin());
}

PayloadResult encodePayload(const Message& message)
{
    return std::visit([](const auto& payload) -> PayloadResult {
        using T = std::decay_t<decltype(payload)>;
        if constexpr (std::is_same_v<T, TouchGesture>) {
            const auto phase = static_cast<std::uint8_t>(payload.phase);
            if (!validPhase(phase)) {
                return FrameError::InvalidGesturePhase;
            }
            if (!std::isfinite(payload.dxPx) || !std::isfinite(payload.dyPx)
                || !std::isfinite(payload.scale)) {
                return FrameError::NonFiniteGestureValue;
            }
            if (payload.scale <= 0.0F) {
                return FrameError::InvalidGestureScale;
            }

            Bytes bytes;
            bytes.reserve(TouchPayloadSize);
            bytes.push_back(phase);
            bytes.insert(bytes.end(), 3, 0);
            appendU32(bytes, std::bit_cast<std::uint32_t>(payload.dxPx));
            appendU32(bytes, std::bit_cast<std::uint32_t>(payload.dyPx));
            appendU32(bytes, std::bit_cast<std::uint32_t>(payload.scale));
            return EncodedPayload{TouchGestureType, std::move(bytes)};
        } else if constexpr (std::is_same_v<T, ClipboardTextUtf8>) {
            if (payload.text.size() > MaxTextBytes) {
                return FrameError::PayloadTooLarge;
            }
            const auto* data = reinterpret_cast<const std::uint8_t*>(payload.text.data());
            const std::span<const std::uint8_t> bytes(data, payload.text.size());
            if (!validUtf8(bytes)) {
                return FrameError::InvalidUtf8;
            }
            return EncodedPayload{ClipboardTextType, Bytes(bytes.begin(), bytes.end())};
        } else {
            if (payload.png.size() > MaxPngBytes) {
                return FrameError::PayloadTooLarge;
            }
            if (!hasPngSignature(payload.png)) {
                return FrameError::InvalidPng;
            }
            return EncodedPayload{ClipboardImageType, payload.png};
        }
    }, message);
}

}

EncodeResult encodeFrame(const Message& message)
{
    auto payloadResult = encodePayload(message);
    if (const auto* error = std::get_if<FrameError>(&payloadResult)) {
        return *error;
    }

    auto payload = std::get<EncodedPayload>(std::move(payloadResult));
    Bytes bytes;
    bytes.reserve(HeaderSize + payload.bytes.size());
    bytes.insert(bytes.end(), Magic.begin(), Magic.end());
    bytes.push_back(Version);
    bytes.push_back(payload.type);
    appendU16(bytes, 0);
    appendU32(bytes, static_cast<std::uint32_t>(payload.bytes.size()));
    bytes.insert(bytes.end(), payload.bytes.begin(), payload.bytes.end());
    return bytes;
}

DecodeResult decodeFrame(std::span<const std::uint8_t> bytes)
{
    if (bytes.size() < HeaderSize) {
        return FrameError::NeedMoreData;
    }
    if (!std::equal(Magic.begin(), Magic.end(), bytes.begin())) {
        return FrameError::BadMagic;
    }
    if (bytes[4] != Version) {
        return FrameError::UnsupportedVersion;
    }

    const std::uint8_t type = bytes[5];
    const std::uint16_t flags = readU16(bytes, 6);
    if (flags != 0) {
        return FrameError::NonZeroFlags;
    }
    const std::uint32_t payloadSize = readU32(bytes, 8);

    std::size_t maximumPayload = 0;
    switch (type) {
    case TouchGestureType:
        if (payloadSize != TouchPayloadSize) {
            return FrameError::InvalidPayloadLength;
        }
        maximumPayload = TouchPayloadSize;
        break;
    case ClipboardTextType:
        maximumPayload = MaxTextBytes;
        break;
    case ClipboardImageType:
        maximumPayload = MaxPngBytes;
        break;
    default:
        return FrameError::UnknownMessageType;
    }
    if (payloadSize > maximumPayload) {
        return FrameError::PayloadTooLarge;
    }

    const std::size_t frameSize = HeaderSize + static_cast<std::size_t>(payloadSize);
    if (bytes.size() < frameSize) {
        return FrameError::NeedMoreData;
    }
    const auto payload = bytes.subspan(HeaderSize, payloadSize);

    if (type == TouchGestureType) {
        const std::uint8_t phase = payload[0];
        if (!validPhase(phase)) {
            return FrameError::InvalidGesturePhase;
        }
        if (payload[1] != 0 || payload[2] != 0 || payload[3] != 0) {
            return FrameError::NonZeroPadding;
        }
        const float dxPx = std::bit_cast<float>(readU32(payload, 4));
        const float dyPx = std::bit_cast<float>(readU32(payload, 8));
        const float scale = std::bit_cast<float>(readU32(payload, 12));
        if (!std::isfinite(dxPx) || !std::isfinite(dyPx) || !std::isfinite(scale)) {
            return FrameError::NonFiniteGestureValue;
        }
        if (scale <= 0.0F) {
            return FrameError::InvalidGestureScale;
        }
        return DecodedFrame{
            TouchGesture{static_cast<GesturePhase>(phase), dxPx, dyPx, scale}, frameSize};
    }

    if (type == ClipboardTextType) {
        if (!validUtf8(payload)) {
            return FrameError::InvalidUtf8;
        }
        std::string text;
        if (!payload.empty()) {
            const auto* data = reinterpret_cast<const char*>(payload.data());
            text.assign(data, payload.size());
        }
        return DecodedFrame{ClipboardTextUtf8{std::move(text)}, frameSize};
    }

    if (!hasPngSignature(payload)) {
        return FrameError::InvalidPng;
    }
    return DecodedFrame{ClipboardImagePng{Bytes(payload.begin(), payload.end())}, frameSize};
}

}
