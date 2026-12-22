#include "display/frame_clock.hpp"
#include "test_support.hpp"

int main() {
    vqt::FrameClock clock;
    CHECK(clock.waitMs(99000, true) == 0);
    clock.presented(100000, 4167);
    CHECK(clock.waitMs(100050, true) == 0);
    CHECK(clock.waitMs(100900, true) == 0);
    CHECK(clock.waitMs(108400, true) == 0);
    CHECK(clock.waitMs(109200, true) == 0);
    CHECK(clock.waitMs(116750, true) == 1);
    CHECK(clock.waitMs(117450, true) == 0);
    clock.presented(120835, 4167);
    CHECK(clock.waitMs(123900, true) == 1);
    CHECK(clock.waitMs(125100, false) == 0);
    CHECK(clock.waitMs(132700, true) == 0);
    CHECK(clock.waitMs(199000, true) == 0); // stale
    clock.presented(200000, 16667);
    for (int i = 0; i < 10; ++i)
        CHECK(clock.waitMs(200010 + i * 8000, true) == 0);
    clock.presented(300000, 0);
    CHECK(clock.waitMs(300100, true) == 0);
}
