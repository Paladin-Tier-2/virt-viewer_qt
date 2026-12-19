#include "mouse_wheel.hpp"
#include "test_support.hpp"

int main() {
  vqt::WheelPulse pulse;
  CHECK(pulse.start(120, true) == 30);
  CHECK(pulse.tick() == 30);
  CHECK(pulse.start(120, true) == 30);
  CHECK(pulse.tick() == 60);
  CHECK(pulse.tick() == 60);
  CHECK(pulse.reverses(-120));
  CHECK(pulse.drain() == 30);
  CHECK(pulse.empty());
  CHECK(pulse.start(-120, false) == -60);
  CHECK(pulse.tick() == -60);
  CHECK(pulse.empty());
  CHECK(pulse.drain() == 0);

  vqt::MouseWheelAccumulator fine;
  CHECK(fine.consume(15, 1.0, true) == 15);
  CHECK(fine.consume(-15, 1.5, true) == -22);
  CHECK(fine.consume(-15, 1.5, true) == -23);
  CHECK(fine.consume(1, 0.5, true) == 0);
  CHECK(fine.consume(-1, 0.5, true) == 0);
  CHECK(fine.consume(120, 2.0, true) == 240);
  CHECK(fine.consume(100000, 10.0, true) == 7680);
  vqt::MouseWheelAccumulator vertical;
  vqt::MouseWheelAccumulator horizontal;
  CHECK(vertical.consume(120, 1.0) == 1);
  CHECK(vertical.consume(-240, 1.0) == -2);
  CHECK(vertical.consume(360, 1.0) == 3);
  CHECK(vertical.consume(0, 1.0) == 0);

  for (int i = 0; i < 7; ++i) {
    CHECK(vertical.consume(15, 1.0) == 0);
  }
  CHECK(horizontal.consume(-120, 1.0) == -1);
  CHECK(vertical.consume(15, 1.0) == 1);
  CHECK(vertical.consume(-60, 1.0) == 0);
  CHECK(vertical.consume(60, 1.0) == 0);
  CHECK(vertical.consume(-120, 1.0) == -1);

  CHECK(vertical.consume(120, 0.5) == 0);
  CHECK(vertical.consume(120, 0.5) == 1);
  CHECK(vertical.consume(-120, 0.5) == 0);
  CHECK(vertical.consume(-120, 0.5) == -1);
  CHECK(vertical.consume(120, 2.0) == 2);
  CHECK(vertical.consume(-120, 2.0) == -2);
  CHECK(vertical.consume(120, 1.5) == 1);
  CHECK(vertical.consume(120, 1.5) == 2);
}
