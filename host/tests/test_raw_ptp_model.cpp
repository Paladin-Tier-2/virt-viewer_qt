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

} // namespace

int main() {
    testOneFingerIgnoredAndTwoFingerContinuousTracking();
    testTwoFingerTapSuppressed();
    testThirdFingerAndFocusLossSuppressUntilLift();
    testExplicitCancelSuppressesHeldPair();
    testPinchAndSlotSwapPreserveContactIds();
    testInvertScrollFlipsYAxis();
    std::cout << "test_raw_ptp_model: OK\n";
    return 0;
}
