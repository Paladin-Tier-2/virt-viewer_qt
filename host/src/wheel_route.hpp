#pragma once

#include <QWheelEvent>

namespace vqt {

// Qt Wayland attaches the seat's primary pointing device to wheel and finger
// events alike. The wl_pointer axis source survives in QWheelEvent::source().
inline bool waylandWheel(const QWheelEvent &event, bool wayland) noexcept {
  return wayland && event.source() == Qt::MouseEventNotSynthesized &&
         event.phase() == Qt::NoScrollPhase && event.pixelDelta().isNull() &&
         !event.angleDelta().isNull();
}

} // namespace vqt
