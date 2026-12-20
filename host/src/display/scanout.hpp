#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>

namespace vqt::scanout {

inline constexpr std::uint32_t MaxDimension = 32768;
inline constexpr std::uint64_t MaxBufferBytes = 256ULL * 1024ULL * 1024ULL;

std::optional<std::uint8_t> drmBytesPerPixel(std::uint32_t fourcc) noexcept;
std::optional<std::uint8_t>
softwareBytesPerPixel(std::uint32_t pixmanFormat) noexcept;

std::optional<std::uint64_t> packedBufferSize(std::uint32_t width,
                                             std::uint32_t height,
                                             std::uint32_t stride,
                                             std::uint8_t bytesPerPixel,
                                             std::uint64_t maxBytes) noexcept;

bool packedBufferFits(std::uint32_t width, std::uint32_t height,
                      std::uint32_t stride, std::uint8_t bytesPerPixel,
                      std::uint64_t maxBytes,
                      std::size_t actualBytes) noexcept;

bool updateRegionFits(std::int32_t x, std::int32_t y, std::int32_t width,
                      std::int32_t height, std::uint32_t boundsWidth,
                      std::uint32_t boundsHeight) noexcept;

}
