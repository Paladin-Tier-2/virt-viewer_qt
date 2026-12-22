#pragma once

#include <QWheelEvent>

namespace vqt {

// Qt Wayland attaches the seat's primary pointing device to wheel and finger
// events alike. Physical wheel events have NoScrollPhase even when the
// compositor also populates pixelDelta alongside angleDelta.
inline bool waylandWheel(const QWheelEvent &event, bool wayland) noexcept {
    return wayland && event.source() == Qt::MouseEventNotSynthesized &&
           event.phase() == Qt::NoScrollPhase && !event.angleDelta().isNull();
}

} // namespace vqt
