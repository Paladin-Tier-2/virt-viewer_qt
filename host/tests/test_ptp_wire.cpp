#include "input/ptp_wire.hpp"
#include "test_support.hpp"

#include <cstdint>
#include <iostream>
#include <span>
#include <variant>

using namespace vqt::ptp;

namespace {

void testRoundTripActiveContacts() {
    Frame frame{};
    frame.contactCount  = 2;
    frame.buttons       = 0;
    frame.frameFlags    = FlagHostScanTimeValid;
    frame.scanTime100us = 0xABCD;
    frame.contacts[0]   = Contact{true, true, 4, 960, 750};
    frame.contacts[1]   = Contact{true, false, 5, 1440, 750};

    const auto encoded = encodeFrame(frame);
    CHECK(std::holds_alternative<WireBytes>(encoded));
    const auto &bytes = std::get<WireBytes>(encoded);
    CHECK(bytes.size() == FrameSize);
    CHECK(bytes[0] == 'P' && bytes[1] == 'T' && bytes[2] == 'P' && bytes[3] == '1');
    CHECK(bytes[4] == ProtocolVersion);
    CHECK(bytes[5] == 2);
    CHECK(bytes[6] == 0);
    CHECK(bytes[7] == FlagHostScanTimeValid);
    CHECK(bytes[8] == 0xCD && bytes[9] == 0xAB);
    CHECK(bytes[10] == (1U | 2U | (4U << 2U)));
    CHECK(bytes[15] == (1U | 0U | (5U << 2U)));
    CHECK(bytes[35] == 0);

    const auto decoded = decodeFrame(bytes);
    CHECK(std::holds_alternative<Frame>(decoded));
    CHECK(std::get<Frame>(decoded) == frame);
}

void testValidationErrors() {
    Frame valid{};
    valid.contactCount   = 1;
    valid.contacts[0]    = Contact{true, true, 15, DefaultMaxX, DefaultMaxY};
    const auto goodBytes = std::get<WireBytes>(encodeFrame(valid));

    CHECK(std::get<WireError>(decodeFrame(std::span<const std::uint8_t>(
              goodBytes.data(), FrameSize - 1))) == WireError::NeedMoreData);

    auto mutateAndExpect = [&](std::size_t idx, std::uint8_t val, WireError expected) {
        auto bad = goodBytes;
        bad[idx] = val;
        CHECK(std::get<WireError>(decodeFrame(bad)) == expected);
    };

    mutateAndExpect(0, 'X', WireError::BadMagic);
    mutateAndExpect(4, 2, WireError::UnsupportedVersion);
    mutateAndExpect(5, 6, WireError::InvalidContactCount);
    mutateAndExpect(6, 0x02, WireError::InvalidButtons);
    mutateAndExpect(7, 0x02, WireError::InvalidFrameFlags);
    mutateAndExpect(10, static_cast<std::uint8_t>(goodBytes[10] | 0x80U),
                    WireError::InvalidContactFlags);
    mutateAndExpect(35, 1, WireError::NonZeroReserved);

    {
        Frame badFrame          = valid;
        badFrame.contacts[0].id = 16;
        CHECK(std::get<WireError>(encodeFrame(badFrame)) == WireError::InvalidContactId);
    }
    {
        Frame badFrame         = valid;
        badFrame.contacts[0].x = DefaultMaxX + 1;
        CHECK(std::get<WireError>(encodeFrame(badFrame)) == WireError::CoordinateOutOfRange);
    }
    {
        Frame badFrame         = valid;
        badFrame.contacts[0].y = DefaultMaxY + 1;
        CHECK(std::get<WireError>(encodeFrame(badFrame)) == WireError::CoordinateOutOfRange);
    }
}

} // namespace

int main() {
    testRoundTripActiveContacts();
    testValidationErrors();
    std::cout << "test_ptp_wire: OK\n";
    return 0;
}
