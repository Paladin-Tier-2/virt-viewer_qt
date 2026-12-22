#pragma once

#include "unique_fd.hpp"

#include <cstdint>
#include <functional>
#include <vector>

namespace vqt {

struct DmaBufFormat {
    std::uint32_t fourcc;
    std::uint64_t modifier;
    bool operator==(const DmaBufFormat &) const = default;
};

struct DmaBufLayout {
    DmaBufFormat format;
    std::uint32_t width, height, stride, offset;
    bool y0Top;
};

// Registration imports the image, but only Present grants access to pixels.
// A rejected import leaves the existing scanout and snapshot untouched.
struct DmaBufPool {
    std::function<std::vector<DmaBufFormat>()> formats;
    std::function<bool(std::uint64_t, UniqueFd, const DmaBufLayout &)> add;
    std::function<void(std::uint64_t)> remove;
};

} // namespace vqt
