#include "input/pointer_confinement.hpp"

#include <QWindow>

#if defined(VQT_POINTER_CONSTRAINTS) && QT_FEATURE_wayland == 1
#include "pointer-constraints-client.h"
#include <QGuiApplication>
#include <qpa/qplatformnativeinterface.h>
#include <wayland-client.h>

#include <cstring>

namespace vqt {

PointerConfinement::PointerConfinement(QWindow &window) : window_(window) {
    auto *wayland = qGuiApp->nativeInterface<QNativeInterface::QWaylandApplication>();
    if (!wayland || !wayland->display()) return;

    // Discover the manager asynchronously. Destroying the registry on focus
    // loss also cancels discovery if the user switches away immediately.
    static const wl_registry_listener listener{
        [](void *data, wl_registry *registry, uint32_t name, const char *type, uint32_t) {
        auto &self            = *static_cast<PointerConfinement *>(data);
        const auto &interface = zwp_pointer_constraints_v1_interface;
        if (self.constraint_ || std::strcmp(type, interface.name)) return;

        auto *native = QGuiApplication::platformNativeInterface();
        if (!native) return;
        auto *surface =
            static_cast<wl_surface *>(native->nativeResourceForWindow("surface", &self.window_));
        auto *app     = qGuiApp->nativeInterface<QNativeInterface::QWaylandApplication>();
        auto *pointer = app ? app->pointer() : nullptr;
        if (!surface || !pointer) return;

        auto *manager = static_cast<zwp_pointer_constraints_v1 *>(
            wl_registry_bind(registry, name, &interface, 1));
        if (!manager) return;
        // A null region follows the surface across resizes and fractional scaling.
        self.constraint_ = zwp_pointer_constraints_v1_confine_pointer(
            manager, surface, pointer, nullptr, ZWP_POINTER_CONSTRAINTS_V1_LIFETIME_PERSISTENT);
        zwp_pointer_constraints_v1_destroy(manager);
    }, [](void *, wl_registry *, uint32_t) {}};
    registry_ = wl_display_get_registry(wayland->display());
    if (registry_) wl_registry_add_listener(registry_, &listener, this);
}

PointerConfinement::~PointerConfinement() {
    if (constraint_) zwp_confined_pointer_v1_destroy(constraint_);
    if (registry_) wl_registry_destroy(registry_);
}

} // namespace vqt

#else
namespace vqt {
PointerConfinement::PointerConfinement(QWindow &window) : window_(window) {}

PointerConfinement::~PointerConfinement() = default;
} // namespace vqt
#endif
