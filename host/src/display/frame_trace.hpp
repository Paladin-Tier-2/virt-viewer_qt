#pragma once

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <glib.h>
#include <mutex>
#include <vector>

namespace vqt {

struct FrameEvent {
    std::int64_t time;
    std::uint64_t frame;
    const char *name; // All trace sites use static event names.
    std::int64_t value;
    std::int64_t extra;
};

// One viewer session per process. Fence replies arrive on a GIO worker
// while the GUI thread can be swapping buffers or closing the overlay.
class FrameEvents {
  public:
    bool enabled() const { return active_.load(std::memory_order_relaxed); }

    void start() {
        std::lock_guard lock(mutex_);
        events_.reserve(1024);
        active_ = true;
    }

    void append(FrameEvent event) {
        std::lock_guard lock(mutex_);
        if (enabled()) events_.push_back(event);
    }

    std::vector<FrameEvent> take(bool stop = false) {
        std::vector<FrameEvent> batch;
        if (!stop) batch.reserve(1024);
        std::lock_guard lock(mutex_);
        if (stop) active_ = false;
        batch.swap(events_);
        return batch;
    }

  private:
    std::atomic<bool> active_{false};
    std::mutex mutex_;
    std::vector<FrameEvent> events_;
};

inline FrameEvents frameEvents;

inline bool traceToStderr() {
    static const bool enabled = g_strcmp0(g_getenv("VQT_FRAME_TRACE"), "1") == 0;
    return enabled;
}

inline bool traceFrames() {
    return traceToStderr() || frameEvents.enabled();
}

inline void traceFrame(std::uint64_t id, const char *event, std::int64_t value = 0,
                       std::int64_t extra = 0) {
    if (!traceFrames()) return;
    const auto now = g_get_monotonic_time();
    if (frameEvents.enabled()) frameEvents.append({now, id, event, value, extra});
    if (traceToStderr())
        std::fprintf(stderr,
                     "vqt-frame %" G_GINT64_FORMAT " %" G_GUINT64_FORMAT " %s %" G_GINT64_FORMAT
                     " %" G_GINT64_FORMAT "\n",
                     now, id, event, value, extra);
}

} // namespace vqt
