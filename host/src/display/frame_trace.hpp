#pragma once

#include <cstdint>
#include <cstdio>
#include <glib.h>

namespace vqt {

inline bool traceFrames() {
    static const bool enabled = g_strcmp0(g_getenv("VQT_FRAME_TRACE"), "1") == 0;
    return enabled;
}

inline void traceFrame(std::uint64_t id, const char *event, std::int64_t value = 0,
                       std::int64_t extra = 0) {
    if (traceFrames())
        std::fprintf(stderr,
                     "vqt-frame %" G_GINT64_FORMAT " %" G_GUINT64_FORMAT " %s %" G_GINT64_FORMAT
                     " %" G_GINT64_FORMAT "\n",
                     g_get_monotonic_time(), id, event, value, extra);
}

} // namespace vqt
