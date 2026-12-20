#include "test_support.hpp"
#include "input/wheel_route.hpp"
#include <QPointingDevice>

int main() {
  const QPointingDevice seat(QStringLiteral("touchpad"), 0,
                             QInputDevice::DeviceType::TouchPad,
                             QPointingDevice::PointerType::Finger,
                             QInputDevice::Capability::Position, 10, 0,
                             QStringLiteral("seat0"));
  const auto wheel = [&](QPoint angles, QPoint pixels = {},
                         Qt::ScrollPhase phase = Qt::NoScrollPhase,
                         Qt::MouseEventSource source = Qt::MouseEventNotSynthesized) {
    return QWheelEvent({}, {}, pixels, angles, Qt::NoButton, Qt::NoModifier,
                       phase, false, source, &seat);
  };
  CHECK(vqt::waylandWheel(wheel({0, -120}), true));
  CHECK(vqt::waylandWheel(wheel({15, 0}), true));
  CHECK(!vqt::waylandWheel(wheel({0, 120}), false));
  CHECK(!vqt::waylandWheel(wheel({0, -120}, {0, -10}), true));
  CHECK(!vqt::waylandWheel(wheel({0, -120}, {}, Qt::NoScrollPhase,
                                  Qt::MouseEventSynthesizedBySystem), true));
  for (auto phase : {Qt::ScrollBegin, Qt::ScrollUpdate, Qt::ScrollEnd,
                     Qt::ScrollMomentum})
    CHECK(!vqt::waylandWheel(wheel({0, 120}, {}, phase), true));
  CHECK(!vqt::waylandWheel(wheel({}), true));
}
