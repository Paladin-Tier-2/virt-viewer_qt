#include "input/ptp_model.hpp"
#include "test_support.hpp"

#include <cstdint>
#include <iostream>
#include <limits>

using namespace vqt::ptp;

namespace {

constexpr std::uint64_t Ms(std::uint64_t ms) {
    return ms * 1'000'000ULL;
}

void testPanInvariantRadiusAndCleanLift() {
    PtpContactModel model;
    CHECK(!model.active());

    const auto f0 = model.onTouchpadScroll(10.0F, -15.0F, false, Ms(100));
    CHECK(f0.size() == 2);
    CHECK(model.active());
    CHECK(f0[0].contactCount == 2);
    CHECK(f0[0].contacts[0].confidence && f0[0].contacts[0].tipSwitch);
    CHECK(f0[0].contacts[1].confidence && f0[0].contacts[1].tipSwitch);
    CHECK(f0[0].contacts[0].id == 0 && f0[0].contacts[1].id == 1);
    CHECK(f0[1].scanTime100us != f0[0].scanTime100us);

    const std::uint16_t sep0 =
        static_cast<std::uint16_t>(f0[0].contacts[1].x - f0[0].contacts[0].x);
    CHECK(sep0 == 480);
    CHECK(f0[1].contacts[1].x - f0[1].contacts[0].x == sep0);

    const auto f1 = model.onTouchpadScroll(20.0F, -20.0F, false, Ms(108));
    CHECK(f1.size() == 1);
    CHECK(f1[0].contacts[1].x - f1[0].contacts[0].x == sep0);
    CHECK(f1[0].contacts[0].y == f1[0].contacts[1].y);

    const auto endFrames = model.onTouchpadScroll(0.0F, 0.0F, true, Ms(116));
    CHECK(endFrames.size() == 1);
    CHECK(!model.active());
    CHECK(endFrames[0].contacts[0].confidence && !endFrames[0].contacts[0].tipSwitch);
    CHECK(endFrames[0].contacts[1].confidence && !endFrames[0].contacts[1].tipSwitch);
    CHECK(endFrames[0].contacts[0].x == f1[0].contacts[0].x);
    CHECK(endFrames[0].contacts[0].y == f1[0].contacts[0].y);
}

void testSubThresholdPanSuppressesTap() {
    PtpContactModel model;
    CHECK(model.onTouchpadScroll(2.0F, 0.0F, false, Ms(10)).size() == 2);
    const auto end = model.onTouchpadScroll(0.0F, 0.0F, true, Ms(20));
    CHECK(end.size() == 2);
    CHECK(!end[0].contacts[0].confidence && end[0].contacts[0].tipSwitch);
    CHECK(!end[1].contacts[0].confidence && !end[1].contacts[0].tipSwitch);
    CHECK(end[1].scanTime100us != end[0].scanTime100us);
    CHECK(!model.active());
}

void testDiagonalClampAndReversal() {
    PtpContactModel model;
    const auto start = model.onTouchpadScroll(10.0F, 10.0F, false, Ms(10));
    const auto id0   = start[0].contacts[0].id;
    const auto id1   = start[0].contacts[1].id;
    auto move        = [&](float dx, float dy, std::uint64_t time) {
        const auto frames = model.onTouchpadScroll(dx, dy, false, Ms(time));
        CHECK(frames.size() == 1);
        CHECK(frames[0].contacts[0].id == id0 && frames[0].contacts[1].id == id1);
        CHECK(frames[0].contacts[0].tipSwitch && frames[0].contacts[1].tipSwitch);
        CHECK(frames[0].contacts[1].x - frames[0].contacts[0].x == 480);
        CHECK(frames[0].contacts[0].y == frames[0].contacts[1].y);
        return frames[0];
    };
    const auto bottomRight = move(3000.0F, 3000.0F, 20);
    CHECK(bottomRight.contacts[1].x == 7880 && bottomRight.contacts[0].y == 5880);
    CHECK(move(3000.0F, 3000.0F, 30).contacts == bottomRight.contacts);
    const auto reverse = move(-10.0F, -10.0F, 40);
    CHECK(reverse.contacts[0].x == bottomRight.contacts[0].x - 32);
    CHECK(reverse.contacts[0].y == bottomRight.contacts[0].y - 32);
    const auto topLeft = move(-3000.0F, -3000.0F, 50);
    CHECK(topLeft.contacts[0].x == 120 && topLeft.contacts[0].y == 120);
    CHECK(move(-3000.0F, -3000.0F, 60).contacts == topLeft.contacts);
    const auto back = move(10.0F, 10.0F, 70);
    CHECK(back.contacts[0].x == 152 && back.contacts[0].y == 152);
    const auto lift = model.onTouchpadScroll(0.0F, 0.0F, true, Ms(80));
    CHECK(lift.size() == 1 && !lift[0].contacts[0].tipSwitch);
    CHECK(lift[0].contacts[0].id == id0);
}

void testPinchArmedAbortRotateImmunityAndScaling() {
    PtpContactModel model;
    CHECK(model.onPinchBegin(Ms(10)).empty());
    CHECK(model.armed() && !model.active());
    CHECK(model.onPinchRotate(Ms(15)).empty());
    CHECK(model.onPinchEnd(Ms(20)).empty());
    CHECK(!model.armed() && !model.active());

    CHECK(model.onPinchBegin(Ms(100)).empty());
    const auto p0 = model.onPinchUpdate(0.5F, 0.0F, 0.0F, Ms(108));
    CHECK(p0.size() == 2);
    CHECK(p0[0].contacts[0].x == 3700 && p0[0].contacts[1].x == 4300);
    CHECK(p0[1].contacts[0].x == 3550 && p0[1].contacts[1].x == 4450);

    CHECK(model.onPinchRotate(Ms(116)).empty());
    CHECK(model.active());

    const auto pMax = model.onPinchUpdate(3.0F, 0.0F, 0.0F, Ms(124));
    CHECK(pMax[0].contacts[1].x - pMax[0].contacts[0].x == 2080);

    const auto reverse = model.onPinchUpdate(-0.10F, 0.0F, 0.0F, Ms(128));
    CHECK(reverse[0].contacts[1].x - reverse[0].contacts[0].x < 2080);
    const auto pMin = model.onPinchUpdate(-0.95F, 0.0F, 0.0F, Ms(132));
    CHECK(pMin[0].contacts[1].x - pMin[0].contacts[0].x == 200);

    const auto pEnd = model.onPinchEnd(Ms(140));
    CHECK(pEnd.size() == 1);
    CHECK(pEnd[0].contacts[0].confidence && !pEnd[0].contacts[0].tipSwitch);
    CHECK(!model.active());
}

void testScanTimeWraparoundAndIdRotation() {
    PtpContactModel model;
    const std::uint64_t nearWrapNs = 65535ULL * 100'000ULL;
    const auto frames              = model.onTouchpadScroll(20.0F, 0.0F, false, nearWrapNs);
    CHECK(frames[0].scanTime100us == 65535U);
    CHECK(frames[1].scanTime100us == 0U);

    const auto ka = model.onKeepalive(nearWrapNs);
    CHECK(ka.size() == 1 && ka[0].scanTime100us == 1U);

    const auto cancel = model.onCancel(nearWrapNs);
    CHECK(cancel.size() == 2 && cancel[0].scanTime100us == 2U && cancel[1].scanTime100us == 3U);

    std::uint8_t prevId0 = frames[0].contacts[0].id;
    for (int g = 0; g < 9; ++g) {
        const auto s = model.onTouchpadScroll(25.0F, 0.0F, false,
                                              Ms(1000 + static_cast<std::uint64_t>(g) * 50));
        CHECK(s[0].contacts[0].id != prevId0);
        prevId0 = s[0].contacts[0].id;
        model.onTouchpadScroll(0.0F, 0.0F, true, Ms(1020 + static_cast<std::uint64_t>(g) * 50));
    }
}

void testConfigurableGainPreservesPinch() {
    PtpContactModel normal;
    PtpContactModel calmer(ModelConfig{.panGainMmPerPx = 0.12F});
    const auto a = normal.onTouchpadScroll(100.0F, 100.0F, false, Ms(10));
    const auto b = calmer.onTouchpadScroll(100.0F, 100.0F, false, Ms(10));
    CHECK(a[1].contacts[0].x - a[0].contacts[0].x == 320);
    CHECK(b[1].contacts[0].x - b[0].contacts[0].x == 240);
    CHECK(a[1].contacts[0].y - a[0].contacts[0].y == 320);
    CHECK(b[1].contacts[0].y - b[0].contacts[0].y == 240);
    normal.onCancel(Ms(20));
    calmer.onCancel(Ms(20));
    const auto pa = normal.onPinchUpdate(0.5F, 10.0F, -10.0F, Ms(30));
    const auto pb = calmer.onPinchUpdate(0.5F, 10.0F, -10.0F, Ms(30));
    CHECK(pa == pb);
}

void testWidePadHorizontalReversal() {
    PtpContactModel model;
    const auto start = model.onTouchpadScroll(726.0F, 0.0F, false, Ms(10));
    CHECK(start.size() == 2);
    CHECK(start[1].contacts[0].x - start[0].contacts[0].x == 2323);
    const auto id0 = start[0].contacts[0].id;
    const auto id1 = start[0].contacts[1].id;
    auto move      = [&](float dx, std::uint64_t time) {
        const auto frames = model.onTouchpadScroll(dx, 0.0F, false, Ms(time));
        CHECK(frames.size() == 1);
        CHECK(frames[0].contacts[0].id == id0 && frames[0].contacts[1].id == id1);
        CHECK(frames[0].contacts[0].tipSwitch && frames[0].contacts[1].tipSwitch);
        CHECK(frames[0].contacts[1].x - frames[0].contacts[0].x == 480);
        return frames[0];
    };
    const auto right = move(2000.0F, 20);
    CHECK(right.contacts[1].x == 7880);
    CHECK(move(2000.0F, 30).contacts[0].x == right.contacts[0].x);
    CHECK(move(-10.0F, 40).contacts[0].x == right.contacts[0].x - 32);
    const auto left = move(-3000.0F, 50);
    CHECK(left.contacts[0].x == 120);
    CHECK(move(-2000.0F, 60).contacts[0].x == left.contacts[0].x);
    CHECK(move(10.0F, 70).contacts[0].x == left.contacts[0].x + 32);
    const auto lift = model.onTouchpadScroll(0.0F, 0.0F, true, Ms(80));
    CHECK(lift.size() == 1 && !lift[0].contacts[0].tipSwitch);
    CHECK(lift[0].contacts[0].id == id0);
}

void testNonFiniteInputCancelsActiveGesture() {
    PtpContactModel model;
    model.onTouchpadScroll(25.0F, 0.0F, false, Ms(10));
    const auto cancelled =
        model.onTouchpadScroll(std::numeric_limits<float>::quiet_NaN(), 0.0F, false, Ms(20));
    CHECK(cancelled.size() == 2 && !model.active());

    model.onPinchUpdate(0.2F, 0.0F, 0.0F, Ms(30));
    const auto pCancel =
        model.onPinchUpdate(std::numeric_limits<float>::infinity(), 0.0F, 0.0F, Ms(40));
    CHECK(pCancel.size() == 2 && !model.active());
}

} // namespace

int main() {
    testPanInvariantRadiusAndCleanLift();
    testSubThresholdPanSuppressesTap();
    testDiagonalClampAndReversal();
    testPinchArmedAbortRotateImmunityAndScaling();
    testScanTimeWraparoundAndIdRotation();
    testConfigurableGainPreservesPinch();
    testWidePadHorizontalReversal();
    testNonFiniteInputCancelsActiveGesture();
    std::cout << "test_ptp_model: OK\n";
    return 0;
}
