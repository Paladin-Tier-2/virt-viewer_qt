#include "mouse_wheel.hpp"
#include "test_support.hpp"

int main() {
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
