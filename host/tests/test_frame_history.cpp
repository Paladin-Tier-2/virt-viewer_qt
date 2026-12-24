#include "display/frame_history.hpp"
#include "test_support.hpp"

int main() {
    vqt::FrameHistory history;
    history.record(1000, 4000);
    CHECK(history.size() == 0);
    history.record(5000, 4000);
    history.record(5000, 4000);
    history.record(3000, 4000);
    history.record(13000, 4000);
    CHECK(history.size() == 2);
    CHECK(history.stats().meanMs == 6);
    CHECK(history.stats().worstMs == 8);
    CHECK(history.stats().fps > 166 && history.stats().fps < 167);

    // Old spikes must age out even when presentation continues indefinitely.
    for (int i = 1; i <= history.Capacity; ++i)
        history.record(13000 + i * 4000, 4000);
    CHECK(history.size() == history.Capacity);
    CHECK(history.stats().fps == 250);
    CHECK(history.stats().worstMs == 4);
    history.record(425000, 4000);
    CHECK(history.intervalUs(0) == 4000);
    CHECK(history.intervalUs(history.size() - 1) == 12000);

    history.record(1000000, 4000);
    CHECK(history.size() == 0);
    history.record(1004000, 4000);
    CHECK(history.size() == 1);
    history.record(1012000, 8000);
    CHECK(history.size() == 0);
    history.clear();
    history.record(1020000, 8000);
    CHECK(history.size() == 0);
}
