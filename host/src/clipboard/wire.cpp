#include "clipboard/wire.hpp"

#include <algorithm>
#include <array>
#include <optional>
#include <type_traits>
#include <utility>

namespace vqt::wire {
namespace {

constexpr std::array<std::uint8_t, 4> Magic{'V', 'Q', 'T', '1'};
constexpr std::uint8_t Version              = 1;
constexpr std::uint8_t ClipboardTextType    = 2;
constexpr std::uint8_t ClipboardImageType   = 3;
constexpr std::uint8_t ClipboardCapsType    = 4;
constexpr std::uint8_t ClipboardOfferType   = 5;
constexpr std::uint8_t ClipboardRequestType = 6;
constexpr std::uint8_t ClipboardDataType    = 7;
constexpr std::array<std::uint8_t, 8> PngSignature{
    0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a,
};

struct EncodedPayload {
    std::uint8_t type;
    Bytes bytes;
};

using PayloadResult = std::variant<EncodedPayload, FrameError>;

void appendU16(Bytes &bytes, std::uint16_t value) {
    bytes.push_back(static_cast<std::uint8_t>(value & 0xffU));
    bytes.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xffU));
}

void appendU32(Bytes &bytes, std::uint32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8) {
        bytes.push_back(static_cast<std::uint8_t>((value >> shift) & 0xffU));
    }
}

std::uint16_t readU16(std::span<const std::uint8_t> bytes, std::size_t offset) {
    return static_cast<std::uint16_t>(bytes[offset]) |
           static_cast<std::uint16_t>(static_cast<std::uint16_t>(bytes[offset + 1]) << 8U);
}

std::uint32_t readU32(std::span<const std::uint8_t> bytes, std::size_t offset) {
    std::uint32_t value = 0;
    for (unsigned index = 0; index < 4; ++index) {
        value |= static_cast<std::uint32_t>(bytes[offset + index]) << (index * 8U);
    }
    return value;
}

bool isSingleFormat(std::uint8_t format) noexcept {
    return format == FormatText || format == FormatImagePng || format == FormatHtml;
}

std::optional<FrameError> validateDataContent(std::uint8_t format, DataStatus status,
                                              std::span<const std::uint8_t> data) {
    if (!isSingleFormat(format)) {
        return FrameError::InvalidPayload;
    }
    if (status == DataStatus::Unavailable) {
        if (!data.empty()) {
            return FrameError::InvalidPayload;
        }
        return std::nullopt;
    }
    if (status != DataStatus::Ok) {
        return FrameError::InvalidPayload;
    }
    if (format == FormatText || format == FormatHtml) {
        if (data.size() > (format == FormatHtml ? MaxHtmlBytes : MaxTextBytes)) {
            return FrameError::PayloadTooLarge;
        }
        if (format == FormatHtml &&
            (data.empty() || std::find(data.begin(), data.end(), 0) != data.end())) {
            return FrameError::InvalidPayload;
        }
        if (!isValidUtf8(data)) {
            return FrameError::InvalidUtf8;
        }
        return std::nullopt;
    }
    if (data.size() > MaxPngBytes) {
        return FrameError::PayloadTooLarge;
    }
    if (!hasPngSignature(data)) {
        return FrameError::InvalidPng;
    }
    return std::nullopt;
}

PayloadResult encodePayload(const Message &message) {
    return std::visit([](const auto &payload) -> PayloadResult {
        using T = std::decay_t<decltype(payload)>;
        if constexpr (std::is_same_v<T, ClipboardTextUtf8>) {
            if (payload.text.size() > MaxTextBytes) {
                return FrameError::PayloadTooLarge;
            }
            const auto *data = reinterpret_cast<const std::uint8_t *>(payload.text.data());
            const std::span<const std::uint8_t> bytes(data, payload.text.size());
            if (!isValidUtf8(bytes)) {
                return FrameError::InvalidUtf8;
            }
            return EncodedPayload{ClipboardTextType, Bytes(bytes.begin(), bytes.end())};
        } else if constexpr (std::is_same_v<T, ClipboardImagePng>) {
            if (payload.png.size() > MaxPngBytes) {
                return FrameError::PayloadTooLarge;
            }
            if (!hasPngSignature(payload.png)) {
                return FrameError::InvalidPng;
            }
            return EncodedPayload{ClipboardImageType, payload.png};
        } else if constexpr (std::is_same_v<T, ClipboardCaps>) {
            Bytes bytes;
            bytes.reserve(ControlSize);
            appendU32(bytes, payload.features);
            bytes.push_back(payload.ack ? 1U : 0U);
            return EncodedPayload{ClipboardCapsType, std::move(bytes)};
        } else if constexpr (std::is_same_v<T, ClipboardOffer>) {
            if ((payload.formats & ~FormatMask) != 0) {
                return FrameError::InvalidPayload;
            }
            Bytes bytes;
            bytes.reserve(ControlSize);
            appendU32(bytes, payload.generation);
            bytes.push_back(payload.formats);
            return EncodedPayload{ClipboardOfferType, std::move(bytes)};
        } else if constexpr (std::is_same_v<T, ClipboardRequest>) {
            if (!isSingleFormat(payload.format)) {
                return FrameError::InvalidPayload;
            }
            Bytes bytes;
            bytes.reserve(ControlSize);
            appendU32(bytes, payload.generation);
            bytes.push_back(payload.format);
            return EncodedPayload{ClipboardRequestType, std::move(bytes)};
        } else {
            if (const auto err =
                    validateDataContent(payload.format, payload.status, payload.payload)) {
                return *err;
            }
            Bytes bytes;
            bytes.reserve(DataHeaderSize + payload.payload.size());
            appendU32(bytes, payload.generation);
            bytes.push_back(payload.format);
            bytes.push_back(static_cast<std::uint8_t>(payload.status));
            bytes.insert(bytes.end(), payload.payload.begin(), payload.payload.end());
            return EncodedPayload{ClipboardDataType, std::move(bytes)};
        }
    }, message);
}

} // namespace

bool isValidUtf8(std::span<const std::uint8_t> bytes) noexcept {
    std::size_t index = 0;
    while (index < bytes.size()) {
        const std::uint8_t first = bytes[index];
        if (first <= 0x7fU) {
            ++index;
            continue;
        }

        std::size_t continuationCount = 0;
        std::uint32_t codePoint       = 0;
        std::uint32_t minimum         = 0;
        if (first >= 0xc2U && first <= 0xdfU) {
            continuationCount = 1;
            codePoint         = first & 0x1fU;
            minimum           = 0x80U;
        } else if (first >= 0xe0U && first <= 0xefU) {
            continuationCount = 2;
            codePoint         = first & 0x0fU;
            minimum           = 0x800U;
        } else if (first >= 0xf0U && first <= 0xf4U) {
            continuationCount = 3;
            codePoint         = first & 0x07U;
            minimum           = 0x10000U;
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

        if (codePoint < minimum || codePoint > 0x10ffffU ||
            (codePoint >= 0xd800U && codePoint <= 0xdfffU)) {
            return false;
        }
        index += continuationCount + 1;
    }
    return true;
}

bool hasPngSignature(std::span<const std::uint8_t> bytes) noexcept {
    return bytes.size() >= PngSignature.size() &&
           std::equal(PngSignature.begin(), PngSignature.end(), bytes.begin());
}

EncodeResult encodeFrame(const Message &message) {
    auto payloadResult = encodePayload(message);
    if (const auto *error = std::get_if<FrameError>(&payloadResult)) {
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

DecodeResult decodeFrame(std::span<const std::uint8_t> bytes) {
    if (bytes.size() < HeaderSize) {
        return FrameError::NeedMoreData;
    }
    if (!std::equal(Magic.begin(), Magic.end(), bytes.begin())) {
        return FrameError::BadMagic;
    }
    if (bytes[4] != Version) {
        return FrameError::UnsupportedVersion;
    }

    const std::uint8_t type   = bytes[5];
    const std::uint16_t flags = readU16(bytes, 6);
    if (flags != 0) {
        return FrameError::NonZeroFlags;
    }
    const std::uint32_t payloadSize = readU32(bytes, 8);

    std::size_t minimumPayload = 0;
    std::size_t maximumPayload = 0;
    switch (type) {
    case ClipboardTextType:
        maximumPayload = MaxTextBytes;
        break;
    case ClipboardImageType:
        maximumPayload = MaxPngBytes;
        break;
    case ClipboardCapsType:
    case ClipboardOfferType:
    case ClipboardRequestType:
        minimumPayload = ControlSize;
        maximumPayload = ControlSize;
        break;
    case ClipboardDataType:
        minimumPayload = DataHeaderSize;
        maximumPayload = DataHeaderSize + MaxPngBytes;
        break;
    default:
        return FrameError::UnknownMessageType;
    }
    if (payloadSize > maximumPayload) {
        return FrameError::PayloadTooLarge;
    }
    if (payloadSize < minimumPayload) {
        return FrameError::InvalidPayload;
    }

    const std::size_t frameSize = HeaderSize + static_cast<std::size_t>(payloadSize);
    if (bytes.size() < frameSize) {
        return FrameError::NeedMoreData;
    }
    const auto payload = bytes.subspan(HeaderSize, payloadSize);

    if (type == ClipboardTextType) {
        if (!isValidUtf8(payload)) {
            return FrameError::InvalidUtf8;
        }
        std::string text;
        if (!payload.empty()) {
            const auto *data = reinterpret_cast<const char *>(payload.data());
            text.assign(data, payload.size());
        }
        return DecodedFrame{ClipboardTextUtf8{std::move(text)}, frameSize};
    }

    if (type == ClipboardImageType) {
        if (!hasPngSignature(payload)) {
            return FrameError::InvalidPng;
        }
        return DecodedFrame{ClipboardImagePng{Bytes(payload.begin(), payload.end())}, frameSize};
    }

    if (type == ClipboardCapsType) {
        if (payload[4] > 1U) {
            return FrameError::InvalidPayload;
        }
        return DecodedFrame{ClipboardCaps{readU32(payload, 0), payload[4] != 0}, frameSize};
    }

    if (type == ClipboardOfferType) {
        if ((payload[4] & ~FormatMask) != 0) {
            return FrameError::InvalidPayload;
        }
        return DecodedFrame{ClipboardOffer{readU32(payload, 0), payload[4]}, frameSize};
    }

    if (type == ClipboardRequestType) {
        if (!isSingleFormat(payload[4])) {
            return FrameError::InvalidPayload;
        }
        return DecodedFrame{ClipboardRequest{readU32(payload, 0), payload[4]}, frameSize};
    }

    const std::uint32_t generation = readU32(payload, 0);
    const std::uint8_t format      = payload[4];
    const auto status              = static_cast<DataStatus>(payload[5]);
    const auto content             = payload.subspan(DataHeaderSize);
    if (const auto err = validateDataContent(format, status, content)) {
        return *err;
    }
    return DecodedFrame{
        ClipboardData{generation, format, status, Bytes(content.begin(), content.end())},
        frameSize};
}

} // namespace vqt::wire
