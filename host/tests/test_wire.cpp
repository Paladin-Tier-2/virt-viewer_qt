#include "clipboard/wire.hpp"

#include "test_support.hpp"

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <variant>

namespace {

using vqt::wire::Bytes;
using vqt::wire::ClipboardCaps;
using vqt::wire::ClipboardData;
using vqt::wire::ClipboardImagePng;
using vqt::wire::ClipboardOffer;
using vqt::wire::ClipboardRequest;
using vqt::wire::ClipboardTextUtf8;
using vqt::wire::DataStatus;
using vqt::wire::DecodeResult;
using vqt::wire::EncodeResult;
using vqt::wire::FrameError;
using vqt::wire::Message;

Bytes encode(const Message &message) {
    auto result = vqt::wire::encodeFrame(message);
    CHECK(std::holds_alternative<Bytes>(result));
    return std::get<Bytes>(std::move(result));
}

void expectError(const DecodeResult &result, FrameError expected) {
    CHECK(std::holds_alternative<FrameError>(result));
    CHECK(std::get<FrameError>(result) == expected);
}

void expectEncodeError(const EncodeResult &result, FrameError expected) {
    CHECK(std::holds_alternative<FrameError>(result));
    CHECK(std::get<FrameError>(result) == expected);
}

void writeU32(Bytes &bytes, std::size_t offset, std::uint32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8) {
        bytes[offset + shift / 8] = static_cast<std::uint8_t>((value >> shift) & 0xffU);
    }
}

void testClipboardRoundTrips() {
    const Message text   = ClipboardTextUtf8{"clipboard π text"};
    const auto textBytes = encode(text);
    CHECK(textBytes[0] == 'V' && textBytes[1] == 'Q' && textBytes[2] == 'T' && textBytes[3] == '1');
    CHECK(textBytes[4] == 1 && textBytes[5] == 2);
    CHECK(textBytes[6] == 0 && textBytes[7] == 0);
    const auto decodedText = vqt::wire::decodeFrame(textBytes);
    CHECK(std::holds_alternative<vqt::wire::DecodedFrame>(decodedText));
    CHECK((std::get<ClipboardTextUtf8>(std::get<vqt::wire::DecodedFrame>(decodedText).message) ==
           std::get<ClipboardTextUtf8>(text)));

    const Message image   = ClipboardImagePng{{0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a, 0x00}};
    const auto imageBytes = encode(image);
    CHECK(imageBytes[5] == 3);
    const auto decodedImage = vqt::wire::decodeFrame(imageBytes);
    CHECK(std::holds_alternative<vqt::wire::DecodedFrame>(decodedImage));
    CHECK((std::get<ClipboardImagePng>(std::get<vqt::wire::DecodedFrame>(decodedImage).message) ==
           std::get<ClipboardImagePng>(image)));
}

void testConcatenatedFramesAndIncompleteInput() {
    const auto first  = encode(ClipboardTextUtf8{"test"});
    const auto second = encode(ClipboardTextUtf8{"next"});
    Bytes joined      = first;
    joined.insert(joined.end(), second.begin(), second.end());

    const auto decoded = vqt::wire::decodeFrame(joined);
    CHECK(std::holds_alternative<vqt::wire::DecodedFrame>(decoded));
    CHECK(std::get<vqt::wire::DecodedFrame>(decoded).bytesConsumed == first.size());
    expectError(vqt::wire::decodeFrame(std::span<const std::uint8_t>(first).first(11)),
                FrameError::NeedMoreData);
    expectError(
        vqt::wire::decodeFrame(std::span<const std::uint8_t>(first).first(first.size() - 1)),
        FrameError::NeedMoreData);
}

void testBadHeaderRejection() {
    auto bytes = encode(ClipboardTextUtf8{"test"});
    bytes[0]   = 'X';
    expectError(vqt::wire::decodeFrame(bytes), FrameError::BadMagic);

    bytes    = encode(ClipboardTextUtf8{"test"});
    bytes[4] = 2;
    expectError(vqt::wire::decodeFrame(bytes), FrameError::UnsupportedVersion);

    bytes    = encode(ClipboardTextUtf8{"test"});
    bytes[5] = 99;
    expectError(vqt::wire::decodeFrame(bytes), FrameError::UnknownMessageType);

    bytes    = encode(ClipboardTextUtf8{"test"});
    bytes[6] = 1;
    expectError(vqt::wire::decodeFrame(bytes), FrameError::NonZeroFlags);

    bytes    = encode(ClipboardTextUtf8{"test"});
    bytes[5] = 1; // Retired gesture message ID must not be reused.
    expectError(vqt::wire::decodeFrame(bytes), FrameError::UnknownMessageType);
}

void testClipboardBoundaryValidation() {
    auto invalidUtf8 = encode(ClipboardTextUtf8{"valid"});
    invalidUtf8[12]  = 0xff;
    expectError(vqt::wire::decodeFrame(invalidUtf8), FrameError::InvalidUtf8);

    auto invalidPng = encode(ClipboardImagePng{{0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a}});
    invalidPng[12]  = 0;
    expectError(vqt::wire::decodeFrame(invalidPng), FrameError::InvalidPng);

    expectEncodeError(
        vqt::wire::encodeFrame(ClipboardTextUtf8{std::string(vqt::wire::MaxTextBytes + 1, 'x')}),
        FrameError::PayloadTooLarge);
    expectEncodeError(
        vqt::wire::encodeFrame(ClipboardImagePng{Bytes(vqt::wire::MaxPngBytes + 1, 0)}),
        FrameError::PayloadTooLarge);

    auto oversizedTextHeader = encode(ClipboardTextUtf8{"x"});
    writeU32(oversizedTextHeader, 8, static_cast<std::uint32_t>(vqt::wire::MaxTextBytes + 1));
    oversizedTextHeader.resize(vqt::wire::HeaderSize);
    expectError(vqt::wire::decodeFrame(oversizedTextHeader), FrameError::PayloadTooLarge);
}

void testLazyControlAndDataFrames() {
    const auto capsBytes = encode(ClipboardCaps{vqt::wire::FeatureLazy, true});
    CHECK(capsBytes[5] == 4 && capsBytes.size() == vqt::wire::HeaderSize + vqt::wire::ControlSize);
    const auto decodedCaps = vqt::wire::decodeFrame(capsBytes);
    CHECK(std::holds_alternative<vqt::wire::DecodedFrame>(decodedCaps));
    CHECK((std::get<ClipboardCaps>(std::get<vqt::wire::DecodedFrame>(decodedCaps).message) ==
           ClipboardCaps{vqt::wire::FeatureLazy, true}));

    auto badAck = capsBytes;
    badAck[16]  = 2;
    expectError(vqt::wire::decodeFrame(badAck), FrameError::InvalidPayload);

    const auto offerBytes   = encode(ClipboardOffer{42, vqt::wire::FormatMask});
    const auto decodedOffer = vqt::wire::decodeFrame(offerBytes);
    CHECK(std::holds_alternative<vqt::wire::DecodedFrame>(decodedOffer));
    CHECK((std::get<ClipboardOffer>(std::get<vqt::wire::DecodedFrame>(decodedOffer).message) ==
           ClipboardOffer{42, vqt::wire::FormatMask}));
    expectEncodeError(vqt::wire::encodeFrame(ClipboardOffer{1, 0x80}), FrameError::InvalidPayload);

    const auto reqBytes   = encode(ClipboardRequest{42, vqt::wire::FormatImagePng});
    const auto decodedReq = vqt::wire::decodeFrame(reqBytes);
    CHECK(std::holds_alternative<vqt::wire::DecodedFrame>(decodedReq));
    CHECK((std::get<ClipboardRequest>(std::get<vqt::wire::DecodedFrame>(decodedReq).message) ==
           ClipboardRequest{42, vqt::wire::FormatImagePng}));
    expectEncodeError(vqt::wire::encodeFrame(ClipboardRequest{1, vqt::wire::FormatMask}),
                      FrameError::InvalidPayload);
    expectEncodeError(vqt::wire::encodeFrame(ClipboardRequest{1, 0}), FrameError::InvalidPayload);

    const Bytes png{0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a, 0x01};
    const ClipboardData okData{42, vqt::wire::FormatImagePng, DataStatus::Ok, png};
    const auto okBytes   = encode(okData);
    const auto decodedOk = vqt::wire::decodeFrame(okBytes);
    CHECK(std::holds_alternative<vqt::wire::DecodedFrame>(decodedOk));
    CHECK(
        (std::get<ClipboardData>(std::get<vqt::wire::DecodedFrame>(decodedOk).message) == okData));

    const ClipboardData html{
        42, vqt::wire::FormatHtml, DataStatus::Ok, {'<', 'p', '>', 0xcf, 0x80}};
    const auto htmlBytes = encode(html);
    CHECK(std::get<ClipboardData>(
              std::get<vqt::wire::DecodedFrame>(vqt::wire::decodeFrame(htmlBytes)).message) ==
          html);
    auto corruptHtml   = htmlBytes;
    corruptHtml.back() = 0xff;
    expectError(vqt::wire::decodeFrame(corruptHtml), FrameError::InvalidUtf8);
    corruptHtml.back() = 0;
    expectError(vqt::wire::decodeFrame(corruptHtml), FrameError::InvalidPayload);
    expectEncodeError(
        vqt::wire::encodeFrame(ClipboardData{42, vqt::wire::FormatHtml, DataStatus::Ok,
                                             Bytes(vqt::wire::MaxHtmlBytes + 1, 'a')}),
        FrameError::PayloadTooLarge);

    const ClipboardData unavail{42, vqt::wire::FormatText, DataStatus::Unavailable, {}};
    const auto unavailBytes   = encode(unavail);
    const auto decodedUnavail = vqt::wire::decodeFrame(unavailBytes);
    CHECK(std::holds_alternative<vqt::wire::DecodedFrame>(decodedUnavail));
    CHECK((std::get<ClipboardData>(std::get<vqt::wire::DecodedFrame>(decodedUnavail).message) ==
           unavail));

    expectEncodeError(vqt::wire::encodeFrame(
                          ClipboardData{1, vqt::wire::FormatText, DataStatus::Unavailable, {1}}),
                      FrameError::InvalidPayload);
    expectEncodeError(
        vqt::wire::encodeFrame(ClipboardData{1, vqt::wire::FormatImagePng, DataStatus::Ok, {1, 2}}),
        FrameError::InvalidPng);
    expectEncodeError(
        vqt::wire::encodeFrame(ClipboardData{1, vqt::wire::FormatText, DataStatus::Ok, {0xff}}),
        FrameError::InvalidUtf8);
    expectEncodeError(
        vqt::wire::encodeFrame(ClipboardData{1, vqt::wire::FormatText, DataStatus::Ok,
                                             Bytes(vqt::wire::MaxTextBytes + 1, 'a')}),
        FrameError::PayloadTooLarge);

    // Negative decode checks for malformed control and data frames on the wire.
    auto shortCaps = capsBytes;
    writeU32(shortCaps, 8, static_cast<std::uint32_t>(vqt::wire::ControlSize - 1));
    shortCaps.pop_back();
    expectError(vqt::wire::decodeFrame(shortCaps), FrameError::InvalidPayload);

    auto badOfferMask = offerBytes;
    badOfferMask[16]  = 0x80;
    expectError(vqt::wire::decodeFrame(badOfferMask), FrameError::InvalidPayload);

    auto badReqFormat = reqBytes;
    badReqFormat[16]  = vqt::wire::FormatMask;
    expectError(vqt::wire::decodeFrame(badReqFormat), FrameError::InvalidPayload);

    auto shortData = unavailBytes;
    writeU32(shortData, 8, static_cast<std::uint32_t>(vqt::wire::DataHeaderSize - 1));
    shortData.pop_back();
    expectError(vqt::wire::decodeFrame(shortData), FrameError::InvalidPayload);

    auto badStatus = unavailBytes;
    badStatus[17]  = 2;
    expectError(vqt::wire::decodeFrame(badStatus), FrameError::InvalidPayload);

    auto nonEmptyUnavail = unavailBytes;
    writeU32(nonEmptyUnavail, 8, static_cast<std::uint32_t>(vqt::wire::DataHeaderSize + 1));
    nonEmptyUnavail.push_back(0x42);
    expectError(vqt::wire::decodeFrame(nonEmptyUnavail), FrameError::InvalidPayload);

    auto badUtf8Data = encode(ClipboardData{42, vqt::wire::FormatText, DataStatus::Ok, {'o', 'k'}});
    badUtf8Data[vqt::wire::HeaderSize + vqt::wire::DataHeaderSize] = 0xff;
    expectError(vqt::wire::decodeFrame(badUtf8Data), FrameError::InvalidUtf8);

    auto badPngData                                               = okBytes;
    badPngData[vqt::wire::HeaderSize + vqt::wire::DataHeaderSize] = 0x00;
    expectError(vqt::wire::decodeFrame(badPngData), FrameError::InvalidPng);

    auto oversizedPngDataHeader = okBytes;
    writeU32(oversizedPngDataHeader, 8,
             static_cast<std::uint32_t>(vqt::wire::DataHeaderSize + vqt::wire::MaxPngBytes + 1));
    oversizedPngDataHeader.resize(vqt::wire::HeaderSize);
    expectError(vqt::wire::decodeFrame(oversizedPngDataHeader), FrameError::PayloadTooLarge);

    auto oversizedTextData =
        encode(ClipboardData{42, vqt::wire::FormatText, DataStatus::Ok, {'a'}});
    writeU32(oversizedTextData, 8,
             static_cast<std::uint32_t>(vqt::wire::DataHeaderSize + vqt::wire::MaxTextBytes + 1));
    oversizedTextData.resize(
        vqt::wire::HeaderSize + vqt::wire::DataHeaderSize + vqt::wire::MaxTextBytes + 1, 'a');
    expectError(vqt::wire::decodeFrame(oversizedTextData), FrameError::PayloadTooLarge);
}

void run() {
    testClipboardRoundTrips();
    testConcatenatedFramesAndIncompleteInput();
    testBadHeaderRejection();
    testClipboardBoundaryValidation();
    testLazyControlAndDataFrames();
}

} // namespace

int main() {
    try {
        run();
        return EXIT_SUCCESS;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
