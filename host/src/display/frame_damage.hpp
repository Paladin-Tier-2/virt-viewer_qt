#pragma once

#include "display/scanout.hpp"

#include <algorithm>
#include <cstdint>

namespace vqt {

// One bounding box keeps the draw count constant even for fragmented updates.
// Invalid hints must never cause us to leave stale pixels in the snapshot.
struct FrameDamage {
    int x = 0, y = 0, width = 0, height = 0;
    bool full        = false;
    std::uint64_t id = 0;
    // Zero selects the legacy ScanoutDMABUF source.
    std::uint64_t bufferId = 0;
    std::uint64_t count    = 0;

    void add(int left, int top, int w, int h, std::uint32_t columns, std::uint32_t rows) {
        ++count;
        if (full || !scanout::updateRegionFits(left, top, w, h, columns, rows)) {
            full = true;
            return;
        }
        const int right  = std::max(x + width, left + w);
        const int bottom = std::max(y + height, top + h);
        x                = count == 1 ? left : std::min(x, left);
        y                = count == 1 ? top : std::min(y, top);
        width            = right - x;
        height           = bottom - y;
        full = x == 0 && y == 0 && std::uint32_t(width) == columns && std::uint32_t(height) == rows;
    }
};

} // namespace vqt
