#pragma once

class QWindow;
struct wl_registry;
struct zwp_confined_pointer_v1;

namespace vqt {

// Owned only while the viewer is fullscreen and has keyboard focus.
class PointerConfinement {
  public:
    explicit PointerConfinement(QWindow &window);
    ~PointerConfinement();
    PointerConfinement(const PointerConfinement &)            = delete;
    PointerConfinement &operator=(const PointerConfinement &) = delete;

  private:
    QWindow &window_;
    wl_registry *registry_               = nullptr;
    zwp_confined_pointer_v1 *constraint_ = nullptr;
};

} // namespace vqt
