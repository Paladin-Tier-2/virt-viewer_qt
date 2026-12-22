#include "input/ptp_wire.hpp"

#include <array>

namespace vqt::ptp {
namespace {

constexpr std::array<std::uint8_t, 4> Magic{'P', 'T', 'P', '1'};

void writeU16Le(std::uint8_t *dst, std::uint16_t value) {
    dst[0] = static_cast<std::uint8_t>(value & 0xFFU);
    dst[1] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
}

std::uint16_t readU16Le(const std::uint8_t *src) {
    return static_cast<std::uint16_t>(static_cast<std::uint16_t>(src[0]) |
                                      (static_cast<std::uint16_t>(src[1]) << 8U));
}

} // namespace

EncodeResult encodeFrame(const Frame &frame, std::uint16_t maxX, std::uint16_t maxY) {
    if (frame.contactCount > MaxContacts) {
        return WireError::InvalidContactCount;
    }
    if ((frame.buttons & ~0x01U) != 0U) {
        return WireError::InvalidButtons;
    }
    if ((frame.frameFlags & ~FlagHostScanTimeValid) != 0U) {
        return WireError::InvalidFrameFlags;
    }

    WireBytes out{};
    out[0] = Magic[0];
    out[1] = Magic[1];
    out[2] = Magic[2];
    out[3] = Magic[3];
    out[4] = ProtocolVersion;
    out[5] = frame.contactCount;
    out[6] = frame.buttons;
    out[7] = frame.frameFlags;
    writeU16Le(out.data() + 8, frame.scanTime100us);

    for (std::size_t i = 0; i < frame.contactCount; ++i) {
        const Contact &contact = frame.contacts[i];
        if (contact.id > MaxContactId) {
            return WireError::InvalidContactId;
        }
        if (contact.x > maxX || contact.y > maxY) {
            return WireError::CoordinateOutOfRange;
        }
        const std::size_t offset = 10 + i * 5;
        out[offset]              = static_cast<std::uint8_t>((contact.confidence ? 0x01U : 0x00U) |
                                                             (contact.tipSwitch ? 0x02U : 0x00U) |
                                                             ((contact.id & 0x0FU) << 2U));
        writeU16Le(out.data() + offset + 1, contact.x);
        writeU16Le(out.data() + offset + 3, contact.y);
    }

    out[35] = 0;
    return out;
}

DecodeResult decodeFrame(std::span<const std::uint8_t> bytes, std::uint16_t maxX,
                         std::uint16_t maxY) {
    if (bytes.size() < FrameSize) {
        return WireError::NeedMoreData;
    }
    if (bytes[0] != Magic[0] || bytes[1] != Magic[1] || bytes[2] != Magic[2] ||
        bytes[3] != Magic[3]) {
        return WireError::BadMagic;
    }
    if (bytes[4] != ProtocolVersion) {
        return WireError::UnsupportedVersion;
    }
    if (bytes[5] > MaxContacts) {
        return WireError::InvalidContactCount;
    }
    if ((bytes[6] & ~0x01U) != 0U) {
        return WireError::InvalidButtons;
    }
    if ((bytes[7] & ~FlagHostScanTimeValid) != 0U) {
        return WireError::InvalidFrameFlags;
    }
    if (bytes[35] != 0U) {
        return WireError::NonZeroReserved;
    }

    Frame frame{};
    frame.contactCount  = bytes[5];
    frame.buttons       = bytes[6];
    frame.frameFlags    = bytes[7];
    frame.scanTime100us = readU16Le(bytes.data() + 8);

    for (std::size_t i = 0; i < frame.contactCount; ++i) {
        const std::size_t offset   = 10 + i * 5;
        const std::uint8_t flagsId = bytes[offset];
        if ((flagsId & 0xC0U) != 0U) {
            return WireError::InvalidContactFlags;
        }
        const std::uint16_t x = readU16Le(bytes.data() + offset + 1);
        const std::uint16_t y = readU16Le(bytes.data() + offset + 3);
        if (x > maxX || y > maxY) {
            return WireError::CoordinateOutOfRange;
        }
        frame.contacts[i] = Contact{
            .confidence = (flagsId & 0x01U) != 0U,
            .tipSwitch  = (flagsId & 0x02U) != 0U,
            .id         = static_cast<std::uint8_t>((flagsId >> 2U) & 0x0FU),
            .x          = x,
            .y          = y,
        };
    }

    return frame;
}

} // namespace vqt::ptp
