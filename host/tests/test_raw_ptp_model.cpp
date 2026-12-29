#include "input/raw_ptp_model.hpp"
#include "test_support.hpp"

#include <iostream>

using namespace vqt::ptp;

namespace {

constexpr std::uint64_t Ms(std::uint64_t ms) {
    return ms * 1'000'000ULL;
}

RawPadGeometry g15Geometry() {
    return RawPadGeometry{
        .minX          = 0,
        .maxX          = 3990,
        .resX          = 31,
        .minY          = 0,
        .maxY          = 2578,
        .resY          = 31,
        .ptpWidthMm    = 400.0F,
        .ptpHeightMm   = 300.0F,
        .ptpMaxX       = 8000,
        .ptpMaxY       = 6000,
        .tapSuppressMm = 3.0F,
        .invertScroll  = false,
    };
}

void testOneFingerIgnoredAndTwoFingerContinuousTracking() {
    RawPtpModel model(g15Geometry());
    RawSlotSnapshot slots{};

    slots[0] = RawSlot{true, 10, 1500, 1200};
    CHECK(model.onSync(slots, true, Ms(10)).empty());
    CHECK(!model.active());

    slots[1]      = RawSlot{true, 11, 2000, 1200};
    const auto f0 = model.onSync(slots, true, Ms(18));
    CHECK(f0.size() == 1 && model.active());
    CHECK(f0[0].contactCount == 2);
    CHECK(f0[0].contacts[0].tipSwitch && f0[0].contacts[0].confidence);
    CHECK(f0[0].contacts[1].tipSwitch && f0[0].contacts[1].confidence);
    const auto id0 = f0[0].contacts[0].id;
    const auto id1 = f0[0].contacts[1].id;

    // 310 raw units = 10.0 mm -> 200 PTP logical units at 20 units/mm.
    slots[0].x += 310;
    slots[1].x += 310;
    const auto f1 = model.onSync(slots, true, Ms(26));
    CHECK(f1.size() == 1);
    CHECK(f1[0].contacts[0].id == id0 && f1[0].contacts[1].id == id1);
    CHECK(f1[0].contacts[0].x - f0[0].contacts[0].x == 200);
    CHECK(f1[0].contacts[1].x - f0[0].contacts[1].x == 200);

    // Hold still for 5 seconds (keepalive) then reverse direction with same IDs.
    const auto ka = model.onKeepalive(Ms(5000));
    CHECK(ka.size() == 1 && ka[0].contacts[0].id == id0);
    CHECK(ka[0].contacts[0].x == f1[0].contacts[0].x);

    slots[0].x -= 620;
    slots[1].x -= 620;
    const auto f2 = model.onSync(slots, true, Ms(5008));
    CHECK(f2.size() == 1 && f2[0].contacts[0].id == id0);
    CHECK(f1[0].contacts[0].x - f2[0].contacts[0].x == 400);

    // Physical lift of one finger ends the 2-finger gesture cleanly.
    slots[1].active     = false;
    slots[1].trackingId = -1;
    const auto lift     = model.onSync(slots, true, Ms(5016));
    CHECK(lift.size() == 1 && !model.active());
    CHECK(lift[0].contacts[0].confidence && !lift[0].contacts[0].tipSwitch);
    CHECK(lift[0].contacts[1].confidence && !lift[0].contacts[1].tipSwitch);
}

void testTwoFingerTapSuppressed() {
    RawPtpModel model(g15Geometry());
    RawSlotSnapshot slots{};
    slots[0] = RawSlot{true, 1, 1500, 1200};
    slots[1] = RawSlot{true, 2, 2000, 1200};
    CHECK(model.onSync(slots, true, Ms(10)).size() == 1);

    slots[0].active     = false;
    slots[0].trackingId = -1;
    slots[1].active     = false;
    slots[1].trackingId = -1;
    const auto end      = model.onSync(slots, true, Ms(50));
    CHECK(end.size() == 2 && !model.active());
    CHECK(!end[0].contacts[0].confidence && end[0].contacts[0].tipSwitch);
    CHECK(!end[1].contacts[0].confidence && !end[1].contacts[0].tipSwitch);
}

void testThirdFingerAndFocusLossSuppressUntilLift() {
    RawPtpModel model(g15Geometry());
    RawSlotSnapshot slots{};
    slots[0] = RawSlot{true, 1, 1500, 1200};
    slots[1] = RawSlot{true, 2, 2000, 1200};
    CHECK(model.onSync(slots, true, Ms(10)).size() == 1);

    slots[2]             = RawSlot{true, 3, 2500, 1200};
    const auto cancelled = model.onSync(slots, true, Ms(20));
    CHECK(cancelled.size() == 2 && !model.active());
    CHECK(!cancelled[0].contacts[0].confidence);

    // Dropping back to 2 fingers while still suppressed must stay silent.
    slots[2] = RawSlot{};
    CHECK(model.onSync(slots, true, Ms(30)).empty());

    // Lifting to <2 clears suppression.
    slots[1] = RawSlot{};
    CHECK(model.onSync(slots, true, Ms(40)).empty());

    // Entering target while 2 fingers are already down stays suppressed.
    slots[1] = RawSlot{true, 4, 2000, 1200};
    CHECK(model.onSync(slots, false, Ms(50)).empty());
    CHECK(model.onSync(slots, true, Ms(60)).empty());
}

void testExplicitCancelSuppressesHeldPair() {
    RawPtpModel model(g15Geometry());
    RawSlotSnapshot slots{};
    slots[0] = RawSlot{true, 1, 1500, 1200};
    slots[1] = RawSlot{true, 2, 2000, 1200};
    CHECK(model.onSync(slots, true, Ms(10)).size() == 1);

    // Focus can leave and return between hardware reports.
    CHECK(model.onCancel(Ms(20)).size() == 2);
    CHECK(!model.active());
    CHECK(model.onSync(slots, true, Ms(30)).empty());

    slots[1] = RawSlot{};
    CHECK(model.onSync(slots, true, Ms(40)).empty());
    slots[1] = RawSlot{true, 3, 2100, 1200};
    CHECK(model.onSync(slots, true, Ms(50)).size() == 1);
}

void testPinchAndSlotSwapPreserveContactIds() {
    RawPtpModel model(g15Geometry());
    RawSlotSnapshot slots{};
    slots[0]      = RawSlot{true, 20, 1800, 1200};
    slots[1]      = RawSlot{true, 21, 2200, 1200};
    const auto f0 = model.onSync(slots, true, Ms(10));
    CHECK(f0.size() == 1);
    const auto id0 = f0[0].contacts[0].id;
    const auto id1 = f0[0].contacts[1].id;

    // Swap slot indices while spreading fingers apart by >3 mm each (pinch).
    slots[0]      = RawSlot{true, 21, 2355, 1200};
    slots[1]      = RawSlot{true, 20, 1645, 1200};
    const auto f1 = model.onSync(slots, true, Ms(18));
    CHECK(f1.size() == 1);
    CHECK(f1[0].contacts[0].id == id0 && f1[0].contacts[1].id == id1);
    CHECK(f1[0].contacts[0].x < f0[0].contacts[0].x);
    CHECK(f1[0].contacts[1].x > f0[0].contacts[1].x);

    slots[0]        = RawSlot{};
    slots[1]        = RawSlot{};
    const auto lift = model.onSync(slots, true, Ms(26));
    CHECK(lift.size() == 1 && lift[0].contacts[0].confidence && !lift[0].contacts[0].tipSwitch);
}

void testInvertScrollFlipsYAxis() {
    auto geom         = g15Geometry();
    geom.invertScroll = true;
    RawPtpModel model(geom);
    RawSlotSnapshot slots{};
    slots[0]      = RawSlot{true, 1, 1500, 1000};
    slots[1]      = RawSlot{true, 2, 2000, 1000};
    const auto f0 = model.onSync(slots, true, Ms(10));

    slots[0].y += 310;
    slots[1].y += 310;
    const auto f1 = model.onSync(slots, true, Ms(18));
    CHECK(f1.size() == 1 && f0[0].contacts[0].y - f1[0].contacts[0].y == 200);
}

void testResamples143HzTo240HzSmoothlyWithoutOvershoot() {
    RawPtpModel model(g15Geometry());
    constexpr std::uint64_t TickNs = 4'083'333ULL;
    model.setOutputPeriodNs(TickNs);

    RawSlotSnapshot slots{};
    slots[0] = RawSlot{true, 10, 1500, 1200};
    slots[1] = RawSlot{true, 11, 2000, 1200};

    // Touchdown emits immediately; resampling starts once a second sample arrives.
    const auto f0 = model.onSync(slots, true, Ms(100));
    CHECK(f0.size() == 1 && !model.needsResampleTick());
    const auto startX = f0[0].contacts[0].x;

    // Advance at 143 Hz (7 ms, 10 mm = 200 logical units per sample) for 5 steps.
    std::vector<std::uint16_t> xs{startX};
    std::uint64_t nextSyncNs = Ms(107);
    std::uint64_t nextTickNs = Ms(107) + TickNs;
    int syncsSent            = 0;
    while (syncsSent < 5 || model.needsResampleTick()) {
        if (syncsSent < 5 && nextSyncNs <= nextTickNs) {
            slots[0].x += 310;
            slots[1].x += 310;
            CHECK(model.onSync(slots, true, nextSyncNs).empty());
            CHECK(model.needsResampleTick());
            ++syncsSent;
            nextSyncNs += Ms(7);
            continue;
        }
        const auto ticked = model.onTick(nextTickNs);
        if (!ticked.empty()) {
            CHECK(ticked.size() == 1);
            CHECK(ticked[0].contacts[0].x >= xs.back());
            xs.push_back(ticked[0].contacts[0].x);
        }
        nextTickNs += TickNs;
        CHECK(nextTickNs < Ms(250));
    }

    // 5 raw steps (1000 logical units over 35 ms) should produce >= 8 smooth steps
    // and settle at the exact final hardware coordinate without overshoot.
    CHECK(!model.needsResampleTick());
    CHECK(xs.size() >= 8);
    CHECK(xs.back() == startX + 1000);
    for (std::size_t i = 1; i < xs.size(); ++i) {
        CHECK(xs[i] >= xs[i - 1]);
        CHECK(xs[i] - xs[i - 1] <= 140);
    }

    // Duplicate sync while held motionless must not re-arm resampling.
    CHECK(model.onSync(slots, true, Ms(300)).empty());
    CHECK(!model.needsResampleTick());

    // Resuming after a 300 ms hold re-anchors to one interval instead of jumping.
    slots[0].x += 310;
    slots[1].x += 310;
    CHECK(model.onSync(slots, true, Ms(600)).empty());
    CHECK(model.needsResampleTick());
    const auto resumeTick = model.onTick(Ms(604));
    CHECK(resumeTick.size() == 1);
    CHECK(resumeTick[0].contacts[0].x > startX + 1000);
    CHECK(resumeTick[0].contacts[0].x < startX + 1150);
}

void testResampleLiftPreservesVelocityAndShortFlicks() {
    RawPtpModel model(g15Geometry());
    model.setOutputPeriodNs(4'083'333ULL);

    RawSlotSnapshot slots{};
    slots[0]      = RawSlot{true, 1, 1500, 1200};
    slots[1]      = RawSlot{true, 2, 2000, 1200};
    const auto f0 = model.onSync(slots, true, Ms(100));
    CHECK(f0.size() == 1);

    slots[0].x += 310;
    slots[1].x += 310;
    CHECK(model.onSync(slots, true, Ms(107)).empty());
    slots[0].x += 310;
    slots[1].x += 310;
    CHECK(model.onSync(slots, true, Ms(114)).empty());

    const auto t1 = model.onTick(Ms(115));
    CHECK(t1.size() == 1);
    const auto emittedX = t1[0].contacts[0].x;

    // Lifting 1 ms after a tick must stay on the delayed curve, not jump ahead to raw x.
    slots[0]        = {};
    slots[1]        = {};
    const auto lift = model.onSync(slots, true, Ms(116));
    CHECK(lift.size() == 1 && !model.active() && !model.needsResampleTick());
    CHECK(lift[0].contacts[0].confidence && !lift[0].contacts[0].tipSwitch);
    CHECK(lift[0].contacts[0].x >= emittedX);
    CHECK(lift[0].contacts[0].x - emittedX <= 40);

    // A short >3 mm flick lifted before any tick fires must still emit its motion.
    slots[0]      = RawSlot{true, 3, 1500, 1200};
    slots[1]      = RawSlot{true, 4, 2000, 1200};
    const auto g0 = model.onSync(slots, true, Ms(200));
    CHECK(g0.size() == 1);
    slots[0].x += 310;
    slots[1].x += 310;
    CHECK(model.onSync(slots, true, Ms(207)).empty());
    slots[0]         = {};
    slots[1]         = {};
    const auto flick = model.onSync(slots, true, Ms(208));
    CHECK(flick.size() == 2 && !model.active());
    CHECK(flick[0].contacts[0].tipSwitch && flick[0].contacts[0].x - g0[0].contacts[0].x == 200);
    CHECK(!flick[1].contacts[0].tipSwitch && flick[1].contacts[0].x == flick[0].contacts[0].x);
}

void testFastPadAndLowRefreshStayPassThrough() {
    // 250 Hz touchpad (4 ms) on 240 Hz display (4.083 ms) stays pass-through.
    {
        RawPtpModel model(g15Geometry());
        model.setOutputPeriodNs(4'083'333ULL);
        RawSlotSnapshot slots{};
        slots[0] = RawSlot{true, 1, 1500, 1200};
        slots[1] = RawSlot{true, 2, 2000, 1200};
        CHECK(model.onSync(slots, true, Ms(10)).size() == 1);
        slots[0].x += 155;
        slots[1].x += 155;
        CHECK(model.onSync(slots, true, Ms(14)).size() == 1);
        CHECK(!model.needsResampleTick());
    }

    // 143 Hz touchpad (7 ms) on 60 Hz display (16.33 ms) stays pass-through.
    {
        RawPtpModel model(g15Geometry());
        model.setOutputPeriodNs(16'333'333ULL);
        RawSlotSnapshot slots{};
        slots[0] = RawSlot{true, 1, 1500, 1200};
        slots[1] = RawSlot{true, 2, 2000, 1200};
        CHECK(model.onSync(slots, true, Ms(10)).size() == 1);
        slots[0].x += 310;
        slots[1].x += 310;
        CHECK(model.onSync(slots, true, Ms(17)).size() == 1);
        CHECK(!model.needsResampleTick());
    }

    // Slow 20 ms intervals on 60 Hz (16.33 ms > 16 ms cap) must also stay
    // pass-through instead of triggering an invalid delay clamp.
    {
        RawPtpModel model(g15Geometry());
        model.setOutputPeriodNs(16'333'333ULL);
        RawSlotSnapshot slots{};
        slots[0] = RawSlot{true, 1, 1500, 1200};
        slots[1] = RawSlot{true, 2, 2000, 1200};
        CHECK(model.onSync(slots, true, Ms(10)).size() == 1);
        slots[0].x += 310;
        slots[1].x += 310;
        CHECK(model.onSync(slots, true, Ms(30)).size() == 1);
        CHECK(!model.needsResampleTick());
        CHECK(model.onTick(Ms(46)).empty());
        slots[0] = {};
        slots[1] = {};
        CHECK(model.onSync(slots, true, Ms(50)).size() == 1);
    }
}

} // namespace

int main() {
    testOneFingerIgnoredAndTwoFingerContinuousTracking();
    testTwoFingerTapSuppressed();
    testThirdFingerAndFocusLossSuppressUntilLift();
    testExplicitCancelSuppressesHeldPair();
    testPinchAndSlotSwapPreserveContactIds();
    testInvertScrollFlipsYAxis();
    testResamples143HzTo240HzSmoothlyWithoutOvershoot();
    testResampleLiftPreservesVelocityAndShortFlicks();
    testFastPadAndLowRefreshStayPassThrough();
    std::cout << "test_raw_ptp_model: OK\n";
    return 0;
}
