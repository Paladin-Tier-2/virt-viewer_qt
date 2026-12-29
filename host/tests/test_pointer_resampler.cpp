#include "input/pointer_resampler.hpp"
#include "test_support.hpp"

#include <cmath>
#include <iostream>
#include <vector>

using namespace vqt;

namespace {

constexpr std::uint64_t Ms(std::uint64_t ms) {
    return ms * 1'000'000ULL;
}

constexpr std::uint64_t Us(std::uint64_t us) {
    return us * 1'000ULL;
}

void testResamples143HzTouchpadPointerTo240Hz() {
    PointerResampler r;
    constexpr std::uint64_t TickNs = 4'083'333ULL;
    r.setOutputPeriodNs(TickNs);

    // First sample passes through immediately; subsequent 143 Hz samples defer to ticks.
    const auto p0 = r.onMove(100.0, 200.0, Ms(100));
    CHECK(p0.has_value() && p0->x == 100.0 && !r.needsTick());

    std::vector<double> xs{p0->x};
    std::uint64_t nextMoveNs = Ms(107);
    std::uint64_t nextTickNs = Ms(107) + TickNs;
    int movesSent            = 0;
    double curX              = 100.0;
    while (movesSent < 5 || r.needsTick()) {
        if (movesSent < 5 && nextMoveNs <= nextTickNs) {
            curX += 14.0;
            CHECK(!r.onMove(curX, 200.0, nextMoveNs).has_value());
            CHECK(r.needsTick());
            ++movesSent;
            nextMoveNs += Ms(7);
            continue;
        }
        if (const auto pt = r.onTick(nextTickNs)) {
            CHECK(pt->x >= xs.back());
            xs.push_back(pt->x);
        }
        nextTickNs += TickNs;
        CHECK(nextTickNs < Ms(250));
    }

    // 5 raw steps (70 px over 35 ms) should produce >= 8 smooth monotonic steps
    // and settle at the exact final coordinate without overshoot.
    CHECK(!r.needsTick());
    CHECK(xs.size() >= 8);
    CHECK(std::abs(xs.back() - 170.0) < 1e-6);
    for (std::size_t i = 1; i < xs.size(); ++i) {
        CHECK(xs[i] >= xs[i - 1]);
        CHECK(xs[i] - xs[i - 1] <= 10.0);
    }
}

void test2000HzMouseStaysZeroLatencyPassThrough() {
    PointerResampler r;
    r.setOutputPeriodNs(4'083'333ULL);

    // Start with 143 Hz touchpad motion so resampling engages.
    CHECK(r.onMove(100.0, 100.0, Ms(10)).has_value());
    CHECK(!r.onMove(114.0, 100.0, Ms(17)).has_value());
    CHECK(r.needsTick());

    // Switching to 2000 Hz mouse (500 us intervals) drops back to pass-through within 2 events.
    r.onMove(115.0, 100.0, Ms(17) + Us(500));
    const auto fast = r.onMove(116.0, 100.0, Ms(17) + Us(1000));
    CHECK(fast.has_value() && fast->x == 116.0 && !r.needsTick());
    const auto fast2 = r.onMove(117.0, 100.0, Ms(17) + Us(1500));
    CHECK(fast2.has_value() && fast2->x == 117.0 && !r.needsTick());
}

void testClickSnapAndLowRefreshPassThrough() {
    PointerResampler r;
    r.setOutputPeriodNs(4'083'333ULL);
    CHECK(r.onMove(50.0, 50.0, Ms(10)).has_value());
    CHECK(!r.onMove(70.0, 50.0, Ms(17)).has_value());
    CHECK(r.needsTick());

    // Clicking snaps immediately to exact cursor coordinate and cancels pending ticks.
    r.snap(72.0, 50.0, Ms(18));
    CHECK(!r.needsTick());
    CHECK(!r.onTick(Ms(22)).has_value());

    // 143 Hz touchpad on 60 Hz display stays pass-through.
    PointerResampler low;
    low.setOutputPeriodNs(16'333'333ULL);
    CHECK(low.onMove(10.0, 10.0, Ms(10)).has_value());
    const auto m1 = low.onMove(24.0, 10.0, Ms(17));
    CHECK(m1.has_value() && m1->x == 24.0 && !low.needsTick());

    // Slow pointer intervals (20 ms) on a 60 Hz display (16.33 ms > 16 ms cap)
    // must stay pass-through instead of triggering an invalid delay clamp.
    PointerResampler slow;
    slow.setOutputPeriodNs(16'333'333ULL);
    CHECK(slow.onMove(10.0, 10.0, Ms(10)).has_value());
    const auto m2 = slow.onMove(24.0, 10.0, Ms(30));
    CHECK(m2.has_value() && m2->x == 24.0 && !slow.needsTick());
    CHECK(!slow.onTick(Ms(46)).has_value());

    // Switching from 240 Hz resampling to 60 Hz mid-motion stops ticks cleanly,
    // even when inputPeriodNs_ exceeds the 60 Hz output period.
    PointerResampler switched;
    switched.setOutputPeriodNs(4'083'333ULL);
    CHECK(switched.onMove(50.0, 50.0, Ms(10)).has_value());
    CHECK(!switched.onMove(70.0, 50.0, Ms(30)).has_value());
    CHECK(switched.needsTick());
    switched.setOutputPeriodNs(16'333'333ULL);
    CHECK(!switched.needsTick());
    CHECK(!switched.onTick(Ms(46)).has_value());
    const auto m3 = switched.onMove(90.0, 50.0, Ms(50));
    CHECK(m3.has_value() && m3->x == 90.0 && !switched.needsTick());
}

} // namespace

int main() {
    testResamples143HzTouchpadPointerTo240Hz();
    test2000HzMouseStaysZeroLatencyPassThrough();
    testClickSnapAndLowRefreshPassThrough();
    std::cout << "test_pointer_resampler: OK\n";
    return 0;
}
