#include "display/presentation_feedback.hpp"

#ifdef VQT_WAYLAND_PRESENTATION
#include "presentation-time-client.h"
#include <QGuiApplication>
#include <QWindow>
#include <qpa/qplatformnativeinterface.h>
#include <wayland-client.h>

#include <cstring>
#include <ctime>
#include <map>

namespace vqt {

struct PresentationFeedback::State {
    using Feedback = struct wp_presentation_feedback;
    Handler handler;
    std::function<void()> ready;
    wl_callback *callback         = nullptr;
    wl_registry *registry         = nullptr;
    wp_presentation *presentation = nullptr;
    std::map<Feedback *, std::uint64_t> pending;
    bool monotonic  = false;
    uint32_t global = 0;

    State(Handler result, std::function<void()> frameReady)
        : handler(std::move(result)), ready(std::move(frameReady)) {
        if (!QGuiApplication::platformName().startsWith("wayland")) return;
        auto *native = QGuiApplication::platformNativeInterface();
        auto *display =
            native ? static_cast<wl_display *>(native->nativeResourceForIntegration("display"))
                   : nullptr;
        if (!display) return;

        // Qt dispatches the default queue. Discovery must never block a paint.
        static const wl_registry_listener listener{
            [](void *data, wl_registry *registry, uint32_t name, const char *type, uint32_t) {
            auto &self = *static_cast<State *>(data);
            if (self.presentation || std::strcmp(type, wp_presentation_interface.name)) return;
            self.global       = name;
            self.presentation = static_cast<wp_presentation *>(
                wl_registry_bind(registry, name, &wp_presentation_interface, 1));
            static const wp_presentation_listener clock{
                [](void *data, wp_presentation *, uint32_t id) {
                static_cast<State *>(data)->monotonic = id == CLOCK_MONOTONIC;
            }};
            if (self.presentation) wp_presentation_add_listener(self.presentation, &clock, data);
        }, [](void *data, wl_registry *, uint32_t name) {
            auto &self = *static_cast<State *>(data);
            if (self.presentation && name == self.global) self.clear();
        }};
        registry = wl_display_get_registry(display);
        if (registry) wl_registry_add_listener(registry, &listener, this);
    }

    void clear() {
        if (callback) wl_callback_destroy(callback);
        callback = nullptr;
        for (auto entry : pending)
            wp_presentation_feedback_destroy(entry.first);
        pending.clear();
        if (presentation) wp_presentation_destroy(presentation);
        presentation = nullptr;
        monotonic    = false;
    }

    ~State() {
        clear();
        if (registry) wl_registry_destroy(registry);
    }

    void finish(Feedback *feedback, Presentation result) {
        result.frame = pending.at(feedback);
        pending.erase(feedback);
        wp_presentation_feedback_destroy(feedback);
        handler(result);
    }

    bool request(QWindow *window, std::uint64_t frame) {
        if (!presentation || !window || !window->isExposed() || pending.size() >= 8) return false;
        auto *native = QGuiApplication::platformNativeInterface();
        auto *surface =
            static_cast<wl_surface *>(native->nativeResourceForWindow("surface", window));
        if (!surface) return false;
        static const wp_presentation_feedback_listener listener{
            [](void *, Feedback *, wl_output *) {},
            [](void *data, Feedback *feedback, uint32_t hi, uint32_t lo, uint32_t ns,
               uint32_t refresh, uint32_t, uint32_t, uint32_t flags) {
            auto &self         = *static_cast<State *>(data);
            const auto seconds = (std::uint64_t(hi) << 32) | lo;
            const auto us      = std::int64_t(seconds * 1000000 + ns / 1000);
            self.finish(feedback, {0, self.monotonic ? us : 0, refresh / 1000, false,
                                   bool(flags & WP_PRESENTATION_FEEDBACK_KIND_VSYNC)});
        },
            [](void *data, Feedback *feedback) {
            static_cast<State *>(data)->finish(feedback, {0, 0, 0, true, false});
        }};
        auto *feedback = wp_presentation_feedback(presentation, surface);
        if (!feedback) return false;
        pending.emplace(feedback, frame);
        wp_presentation_feedback_add_listener(feedback, &listener, this);
        static const wl_callback_listener cadence{[](void *data, wl_callback *cb, uint32_t) {
            auto &self = *static_cast<State *>(data);
            wl_callback_destroy(cb);
            self.callback = nullptr;
            self.ready();
        }};
        if (callback) wl_callback_destroy(callback);
        callback = wl_surface_frame(surface);
        if (callback) wl_callback_add_listener(callback, &cadence, this);
        return callback != nullptr;
    }
};

PresentationFeedback::PresentationFeedback(Handler handler, std::function<void()> ready)
    : state_(std::make_unique<State>(std::move(handler), std::move(ready))) {}

bool PresentationFeedback::request(QWindow *window, std::uint64_t frame) {
    return state_->request(window, frame);
}

#else
namespace vqt {
struct PresentationFeedback::State {};

PresentationFeedback::PresentationFeedback(Handler, std::function<void()>) {}

bool PresentationFeedback::request(QWindow *, std::uint64_t) {
    return false;
}
#endif

PresentationFeedback::~PresentationFeedback() = default;
} // namespace vqt
