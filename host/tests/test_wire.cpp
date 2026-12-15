#include "wire.hpp"

#include "test_support.hpp"

#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <variant>

namespace {

using vqt::wire::Bytes;
using vqt::wire::ClipboardImagePng;
using vqt::wire::ClipboardTextUtf8;
using vqt::wire::DecodeResult;
using vqt::wire::EncodeResult;
using vqt::wire::FrameError;
using vqt::wire::GesturePhase;
using vqt::wire::Message;
using vqt::wire::TouchGesture;

Bytes encode(const Message& message)
{
    auto result = vqt::wire::encodeFrame(message);
    CHECK(std::holds_alternative<Bytes>(result));
    return std::get<Bytes>(std::move(result));
}

void expectError(const DecodeResult& result, FrameError expected)
{
    CHECK(std::holds_alternative<FrameError>(result));
    CHECK(std::get<FrameError>(result) == expected);
}

void expectEncodeError(const EncodeResult& result, FrameError expected)
{
    CHECK(std::holds_alternative<FrameError>(result));
    CHECK(std::get<FrameError>(result) == expected);
}

void writeU32(Bytes& bytes, std::size_t offset, std::uint32_t value)
{
    for (unsigned shift = 0; shift < 32; shift += 8) {
        bytes[offset + shift / 8] = static_cast<std::uint8_t>((value >> shift) & 0xffU);
    }
}

void testTouchRoundTripAndHeader()
{
    const TouchGesture original{GesturePhase::Update, -12.5F, 7.25F, 1.2F};
    const auto bytes = encode(original);

    CHECK(bytes.size() == vqt::wire::HeaderSize + vqt::wire::TouchPayloadSize);
    CHECK(bytes[0] == 'V');
    CHECK(bytes[1] == 'Q');
    CHECK(bytes[2] == 'T');
    CHECK(bytes[3] == '1');
    CHECK(bytes[4] == 1);
    CHECK(bytes[5] == 1);
    CHECK(bytes[6] == 0 && bytes[7] == 0);
    CHECK(bytes[8] == 16 && bytes[9] == 0 && bytes[10] == 0 && bytes[11] == 0);

    const auto decoded = vqt::wire::decodeFrame(bytes);
    CHECK(std::holds_alternative<vqt::wire::DecodedFrame>(decoded));
    const auto& frame = std::get<vqt::wire::DecodedFrame>(decoded);
    CHECK(frame.bytesConsumed == bytes.size());
    CHECK((std::get<TouchGesture>(frame.message) == original));
}

void testClipboardRoundTrips()
{
    const Message text = ClipboardTextUtf8{"clipboard π text"};
    const auto textBytes = encode(text);
    const auto decodedText = vqt::wire::decodeFrame(textBytes);
    CHECK(std::holds_alternative<vqt::wire::DecodedFrame>(decodedText));
    CHECK((std::get<ClipboardTextUtf8>(std::get<vqt::wire::DecodedFrame>(decodedText).message)
           == std::get<ClipboardTextUtf8>(text)));

    const Message image = ClipboardImagePng{{0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a, 0x00}};
    const auto imageBytes = encode(image);
    const auto decodedImage = vqt::wire::decodeFrame(imageBytes);
    CHECK(std::holds_alternative<vqt::wire::DecodedFrame>(decodedImage));
    CHECK((std::get<ClipboardImagePng>(std::get<vqt::wire::DecodedFrame>(decodedImage).message)
           == std::get<ClipboardImagePng>(image)));
}

void testConcatenatedFramesAndIncompleteInput()
{
    const auto first = encode(TouchGesture{GesturePhase::Begin, 0.0F, 0.0F, 1.0F});
    const auto second = encode(ClipboardTextUtf8{"next"});
    Bytes joined = first;
    joined.insert(joined.end(), second.begin(), second.end());

    const auto decoded = vqt::wire::decodeFrame(joined);
    CHECK(std::holds_alternative<vqt::wire::DecodedFrame>(decoded));
    CHECK(std::get<vqt::wire::DecodedFrame>(decoded).bytesConsumed == first.size());
    expectError(vqt::wire::decodeFrame(std::span<const std::uint8_t>(first).first(11)),
                FrameError::NeedMoreData);
    expectError(vqt::wire::decodeFrame(std::span<const std::uint8_t>(first).first(first.size() - 1)),
                FrameError::NeedMoreData);
}

void testBadHeaderRejection()
{
    auto bytes = encode(TouchGesture{GesturePhase::Begin, 0.0F, 0.0F, 1.0F});
    bytes[0] = 'X';
    expectError(vqt::wire::decodeFrame(bytes), FrameError::BadMagic);

    bytes = encode(TouchGesture{GesturePhase::Begin, 0.0F, 0.0F, 1.0F});
    bytes[4] = 2;
    expectError(vqt::wire::decodeFrame(bytes), FrameError::UnsupportedVersion);

    bytes = encode(TouchGesture{GesturePhase::Begin, 0.0F, 0.0F, 1.0F});
    bytes[5] = 99;
    expectError(vqt::wire::decodeFrame(bytes), FrameError::UnknownMessageType);

    bytes = encode(TouchGesture{GesturePhase::Begin, 0.0F, 0.0F, 1.0F});
    bytes[6] = 1;
    expectError(vqt::wire::decodeFrame(bytes), FrameError::NonZeroFlags);

    bytes = encode(TouchGesture{GesturePhase::Begin, 0.0F, 0.0F, 1.0F});
    writeU32(bytes, 8, 15);
    expectError(vqt::wire::decodeFrame(bytes), FrameError::InvalidPayloadLength);
}

void testMalformedGestureRejection()
{
    auto bytes = encode(TouchGesture{GesturePhase::Update, 1.0F, 2.0F, 1.0F});
    bytes[12] = 4;
    expectError(vqt::wire::decodeFrame(bytes), FrameError::InvalidGesturePhase);

    bytes = encode(TouchGesture{GesturePhase::Update, 1.0F, 2.0F, 1.0F});
    bytes[13] = 1;
    expectError(vqt::wire::decodeFrame(bytes), FrameError::NonZeroPadding);

    bytes = encode(TouchGesture{GesturePhase::Update, 1.0F, 2.0F, 1.0F});
    writeU32(bytes, 16, 0x7fc00000U);
    expectError(vqt::wire::decodeFrame(bytes), FrameError::NonFiniteGestureValue);

    bytes = encode(TouchGesture{GesturePhase::Update, 1.0F, 2.0F, 1.0F});
    writeU32(bytes, 20, 0x7f800000U);
    expectError(vqt::wire::decodeFrame(bytes), FrameError::NonFiniteGestureValue);

    bytes = encode(TouchGesture{GesturePhase::Update, 1.0F, 2.0F, 1.0F});
    writeU32(bytes, 24, std::bit_cast<std::uint32_t>(0.0F));
    expectError(vqt::wire::decodeFrame(bytes), FrameError::InvalidGestureScale);

    expectEncodeError(vqt::wire::encodeFrame(TouchGesture{
                          static_cast<GesturePhase>(4), 0.0F, 0.0F, 1.0F}),
                      FrameError::InvalidGesturePhase);
    expectEncodeError(vqt::wire::encodeFrame(TouchGesture{
                          GesturePhase::Update, std::numeric_limits<float>::infinity(), 0.0F, 1.0F}),
                      FrameError::NonFiniteGestureValue);
}

void testClipboardBoundaryValidation()
{
    auto invalidUtf8 = encode(ClipboardTextUtf8{"valid"});
    invalidUtf8[12] = 0xff;
    expectError(vqt::wire::decodeFrame(invalidUtf8), FrameError::InvalidUtf8);

    auto invalidPng = encode(ClipboardImagePng{{0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a}});
    invalidPng[12] = 0;
    expectError(vqt::wire::decodeFrame(invalidPng), FrameError::InvalidPng);

    expectEncodeError(vqt::wire::encodeFrame(ClipboardTextUtf8{
                          std::string(vqt::wire::MaxTextBytes + 1, 'x')}),
                      FrameError::PayloadTooLarge);
    expectEncodeError(vqt::wire::encodeFrame(ClipboardImagePng{
                          Bytes(vqt::wire::MaxPngBytes + 1, 0)}),
                      FrameError::PayloadTooLarge);

    auto oversizedTextHeader = encode(ClipboardTextUtf8{"x"});
    writeU32(oversizedTextHeader, 8,
             static_cast<std::uint32_t>(vqt::wire::MaxTextBytes + 1));
    oversizedTextHeader.resize(vqt::wire::HeaderSize);
    expectError(vqt::wire::decodeFrame(oversizedTextHeader), FrameError::PayloadTooLarge);
}

void run()
{
    testTouchRoundTripAndHeader();
    testClipboardRoundTrips();
    testConcatenatedFramesAndIncompleteInput();
    testBadHeaderRejection();
    testMalformedGestureRejection();
    testClipboardBoundaryValidation();
}

}

int main()
{
    try {
        run();
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
