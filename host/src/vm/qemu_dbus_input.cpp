#include "input/mouse_wheel.hpp"
#include "vm/qemu_dbus.hpp"

#include <cstdio>
#include <cstdlib>

namespace vqt {

namespace {

void callFinished(GObject *source, GAsyncResult *result, gpointer) {
    GError *error   = nullptr;
    GVariant *reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, &error);
    if (error != nullptr) {
        g_warning("QEMU D-Bus call failed: %s", error->message);
        g_error_free(error);
    }
    if (reply != nullptr) {
        g_variant_unref(reply);
    }
}

} // namespace

void QemuDbusClient::sendKey(QNumber qnumber, bool pressed) {
    callAsync("org.qemu.Display1.Keyboard", pressed ? "Press" : "Release",
              g_variant_new("(u)", static_cast<std::uint32_t>(qnumber)));
}

void QemuDbusClient::sendMouseAbsolute(std::uint32_t x, std::uint32_t y) {
    callAsync("org.qemu.Display1.Mouse", "SetAbsPosition", g_variant_new("(uu)", x, y));
}

void QemuDbusClient::sendMouseRelative(int dx, int dy) {
    callAsync("org.qemu.Display1.Mouse", "RelMotion", g_variant_new("(ii)", dx, dy));
}

void QemuDbusClient::sendMouseWheel(int x, int y, double gain) {
    const int dx = wheelX_.consume(x, gain, supportsScroll_);
    const int dy = wheelY_.consume(y, gain, supportsScroll_);
    if (!dx && !dy) return;

    static const bool trace = g_getenv("VQT_WHEEL_TRACE") != nullptr;
    if (trace) {
        const int unit = supportsScroll_ ? 1 : WheelUnitsPerDetent;
        std::fprintf(stderr, "sent %" G_GINT64_FORMAT " %d %d\n", g_get_monotonic_time(), dx * unit,
                     dy * unit);
    }
    if (supportsScroll_) {
        // Qt counts up as positive. QEMU counts down as positive.
        callAsync("org.qemu.Display1.Mouse", "Scroll", g_variant_new("(ii)", dx, -dy));
        return;
    }
    const auto detents = [this](int count, unsigned positive, unsigned negative) {
        const unsigned button = count > 0 ? positive : negative;
        for (int i = 0; i < std::abs(count); ++i) {
            sendMouseButton(button, true);
            sendMouseButton(button, false);
        }
    };
    detents(dy, 3, 4);
    detents(dx, 8, 7);
}

void QemuDbusClient::sendMouseButton(std::uint32_t button, bool pressed) {
    callAsync("org.qemu.Display1.Mouse", pressed ? "Press" : "Release",
              g_variant_new("(u)", button));
}

void QemuDbusClient::callAsync(const char *interfaceName, const char *methodName,
                               GVariant *parameters) {
    g_dbus_connection_call(mainConnection_, nullptr, consolePath_.c_str(), interfaceName,
                           methodName, parameters, G_VARIANT_TYPE_UNIT, G_DBUS_CALL_FLAGS_NONE, -1,
                           nullptr, callFinished, nullptr);
}

} // namespace vqt
