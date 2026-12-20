#include "display/frame_damage.hpp"
#include "display/scanout.hpp"

#include "test_support.hpp"

#include <libdrm/drm_fourcc.h>
#include <pixman.h>

#include <cstdlib>
#include <iostream>
#include <limits>

namespace {

using vqt::scanout::MaxBufferBytes;
using vqt::scanout::packedBufferFits;
using vqt::scanout::packedBufferSize;
using vqt::scanout::updateRegionFits;

void testDrmFormatsDetermineRowBytes()
{
    CHECK(vqt::scanout::drmBytesPerPixel(DRM_FORMAT_XRGB8888) == 4);
    CHECK(vqt::scanout::drmBytesPerPixel(DRM_FORMAT_RGB888) == 3);
    CHECK(vqt::scanout::drmBytesPerPixel(DRM_FORMAT_RGB565) == 2);
    CHECK(vqt::scanout::drmBytesPerPixel(DRM_FORMAT_RGB332) == 1);
    CHECK(!vqt::scanout::drmBytesPerPixel(DRM_FORMAT_NV12));

    CHECK(!packedBufferSize(1920, 1080, 1920 * 4 - 1, 4,
                            MaxBufferBytes));
    CHECK(packedBufferSize(1920, 1080, 1920 * 4, 4, MaxBufferBytes)
          == 1920ULL * 4 * 1080);
    CHECK(packedBufferSize(1920, 1080, 1920 * 3, 3, MaxBufferBytes)
          == 1920ULL * 3 * 1080);
}

void testSoftwareBuffersValidateFormatStrideAndLength()
{
    const auto bpp =
        vqt::scanout::softwareBytesPerPixel(PIXMAN_x8r8g8b8);
    CHECK(bpp == 4);
    CHECK(!vqt::scanout::softwareBytesPerPixel(PIXMAN_a8));
    CHECK(packedBufferFits(64, 32, 256, *bpp, MaxBufferBytes, 8192));
    CHECK(!packedBufferFits(64, 32, 255, *bpp, MaxBufferBytes, 8192));
    CHECK(!packedBufferFits(64, 32, 256, *bpp, MaxBufferBytes, 8191));
    CHECK(!packedBufferFits(32769, 32, 131076, *bpp, MaxBufferBytes,
                            std::numeric_limits<std::size_t>::max()));
}

void testUpdateRegionsAreBoundedWithoutSignedOverflow()
{
    CHECK(updateRegionFits(0, 0, 10, 8, 10, 8));
    CHECK(updateRegionFits(5, 6, 5, 2, 10, 8));
    CHECK(!updateRegionFits(-1, 0, 2, 1, 10, 8));
    CHECK(!updateRegionFits(0, 0, 0, 1, 10, 8));
    CHECK(!updateRegionFits(9, 0, 2, 1, 10, 8));
    CHECK(!updateRegionFits(std::numeric_limits<std::int32_t>::max(), 0,
                            std::numeric_limits<std::int32_t>::max(), 1,
                            10, 8));
}

void run()
{
    testDrmFormatsDetermineRowBytes();
    testSoftwareBuffersValidateFormatStrideAndLength();
    testUpdateRegionsAreBoundedWithoutSignedOverflow();
    vqt::FrameDamage damage;
    damage.add(3, 5, 2, 1, 10, 8);
    damage.add(1, 7, 1, 1, 10, 8);
    CHECK(!damage.full && damage.count == 2);
    CHECK(damage.x == 1 && damage.y == 5 && damage.width == 4 && damage.height == 3);
    damage.add(-1, 0, 1, 1, 10, 8);
    damage.add(2, 2, 1, 1, 10, 8);
    CHECK(damage.full);
    damage = {};
    for (int i = 0; i < 32; ++i) {
        damage.add(0, i, 100, 1, 100, 32);
    }
    CHECK(damage.full && damage.count == 32);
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
