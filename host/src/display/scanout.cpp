#include "display/scanout.hpp"

#include <libdrm/drm_fourcc.h>
#include <pixman.h>

#include <limits>

namespace vqt::scanout {

std::optional<std::uint8_t> drmBytesPerPixel(std::uint32_t fourcc) noexcept
{
    switch (fourcc) {
    case DRM_FORMAT_RGB332:
    case DRM_FORMAT_BGR233:
        return 1;
    case DRM_FORMAT_XRGB4444:
    case DRM_FORMAT_XBGR4444:
    case DRM_FORMAT_RGBX4444:
    case DRM_FORMAT_BGRX4444:
    case DRM_FORMAT_ARGB4444:
    case DRM_FORMAT_ABGR4444:
    case DRM_FORMAT_RGBA4444:
    case DRM_FORMAT_BGRA4444:
    case DRM_FORMAT_XRGB1555:
    case DRM_FORMAT_XBGR1555:
    case DRM_FORMAT_RGBX5551:
    case DRM_FORMAT_BGRX5551:
    case DRM_FORMAT_ARGB1555:
    case DRM_FORMAT_ABGR1555:
    case DRM_FORMAT_RGBA5551:
    case DRM_FORMAT_BGRA5551:
    case DRM_FORMAT_RGB565:
    case DRM_FORMAT_BGR565:
        return 2;
    case DRM_FORMAT_RGB888:
    case DRM_FORMAT_BGR888:
        return 3;
    case DRM_FORMAT_XRGB8888:
    case DRM_FORMAT_XBGR8888:
    case DRM_FORMAT_RGBX8888:
    case DRM_FORMAT_BGRX8888:
    case DRM_FORMAT_ARGB8888:
    case DRM_FORMAT_ABGR8888:
    case DRM_FORMAT_RGBA8888:
    case DRM_FORMAT_BGRA8888:
    case DRM_FORMAT_XRGB2101010:
    case DRM_FORMAT_XBGR2101010:
    case DRM_FORMAT_RGBX1010102:
    case DRM_FORMAT_BGRX1010102:
    case DRM_FORMAT_ARGB2101010:
    case DRM_FORMAT_ABGR2101010:
    case DRM_FORMAT_RGBA1010102:
    case DRM_FORMAT_BGRA1010102:
    case DRM_FORMAT_AYUV:
    case DRM_FORMAT_AVUY8888:
    case DRM_FORMAT_XYUV8888:
    case DRM_FORMAT_XVUY8888:
    case DRM_FORMAT_XVUY2101010:
    case DRM_FORMAT_XVYU2101010:
        return 4;
    case DRM_FORMAT_YUYV:
    case DRM_FORMAT_YVYU:
    case DRM_FORMAT_UYVY:
    case DRM_FORMAT_VYUY:
        return 2;
    default:
        return std::nullopt;
    }
}

std::optional<std::uint8_t>
softwareBytesPerPixel(std::uint32_t pixmanFormat) noexcept
{
    if (pixmanFormat == PIXMAN_a8r8g8b8 || pixmanFormat == PIXMAN_x8r8g8b8) {
        return 4;
    }
    return std::nullopt;
}

std::optional<std::uint64_t> packedBufferSize(std::uint32_t width,
                                             std::uint32_t height,
                                             std::uint32_t stride,
                                             std::uint8_t bytesPerPixel,
                                             std::uint64_t maxBytes) noexcept
{
    if (width == 0 || height == 0 || width > MaxDimension
        || height > MaxDimension || bytesPerPixel == 0
        || stride > static_cast<std::uint32_t>(std::numeric_limits<int>::max())) {
        return std::nullopt;
    }

    const std::uint64_t rowBytes =
        static_cast<std::uint64_t>(width) * bytesPerPixel;
    if (stride < rowBytes) {
        return std::nullopt;
    }

    const std::uint64_t required =
        static_cast<std::uint64_t>(stride) * height;
    if (required > maxBytes) {
        return std::nullopt;
    }
    return required;
}

bool packedBufferFits(std::uint32_t width, std::uint32_t height,
                      std::uint32_t stride, std::uint8_t bytesPerPixel,
                      std::uint64_t maxBytes,
                      std::size_t actualBytes) noexcept
{
    const auto required =
        packedBufferSize(width, height, stride, bytesPerPixel, maxBytes);
    return required && *required <= actualBytes;
}

bool updateRegionFits(std::int32_t x, std::int32_t y, std::int32_t width,
                      std::int32_t height, std::uint32_t boundsWidth,
                      std::uint32_t boundsHeight) noexcept
{
    if (x < 0 || y < 0 || width <= 0 || height <= 0
        || boundsWidth == 0 || boundsHeight == 0) {
        return false;
    }

    const std::int64_t right = static_cast<std::int64_t>(x) + width;
    const std::int64_t bottom = static_cast<std::int64_t>(y) + height;
    return right <= boundsWidth && bottom <= boundsHeight;
}

}
