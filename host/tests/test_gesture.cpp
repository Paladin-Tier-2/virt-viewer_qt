#include "gesture.hpp"

#include "test_support.hpp"

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>

namespace {

using vqt::GestureMachine;
using vqt::wire::GesturePhase;
using vqt::wire::TouchGesture;

void testTouchpadPanLifecycle()
{
    GestureMachine machine;
    const auto beginAndFirstUpdate = machine.onTouchpadScroll(3.0F, -2.0F, false);
    CHECK(beginAndFirstUpdate.size() == 2);
    CHECK(beginAndFirstUpdate[0].phase == GesturePhase::Begin);
    CHECK(beginAndFirstUpdate[0].scale == 1.0F);
    CHECK(beginAndFirstUpdate[1] == TouchGesture{GesturePhase::Update, 3.0F, -2.0F, 1.0F});
    CHECK(machine.active());

    const auto update = machine.onTouchpadScroll(-4.0F, 1.0F, false);
    CHECK(update.size() == 1);
    CHECK(update[0] == TouchGesture{GesturePhase::Update, -4.0F, 1.0F, 1.0F});

    const auto end = machine.onTouchpadScroll(2.0F, -1.0F, true);
    CHECK(end.size() == 2);
    CHECK(end[0] == TouchGesture{GesturePhase::Update, 2.0F, -1.0F, 1.0F});
    CHECK(end[1].phase == GesturePhase::End);
    CHECK(!machine.active());
    CHECK(machine.onTouchpadScroll(0.0F, 0.0F, true).empty());
}

void testTouchpadPanCarriesItsStartAnchor()
{
    GestureMachine machine;
    const auto events = machine.onTouchpadScroll(
        0.0F, 1.0F, false, 0.2F, 0.8F);

    CHECK(events.size() == 2);
    CHECK(events[0] == TouchGesture{GesturePhase::Begin, 0.2F, 0.8F, 1.0F});
    CHECK(events[1] == TouchGesture{GesturePhase::Update, 0.0F, 1.0F, 1.0F});
}

void testPinchLifecycle()
{
    GestureMachine machine;
    const auto begin = machine.onPinch(GesturePhase::Begin, 0.0F, 0.0F, 1.0F);
    CHECK(begin.size() == 1);
    CHECK(begin[0] == TouchGesture{GesturePhase::Begin, 0.0F, 0.0F, 1.0F});

    const auto update = machine.onPinch(GesturePhase::Update, 8.0F, -5.0F, 1.25F);
    CHECK(update.size() == 1);
    CHECK(update[0] == TouchGesture{GesturePhase::Update, 8.0F, -5.0F, 1.25F});

    const auto end = machine.onPinch(GesturePhase::End, 0.0F, 0.0F, 1.25F);
    CHECK(end.size() == 1);
    CHECK(end[0].phase == GesturePhase::End);
    CHECK(!machine.active());
}

void testPanTransitionsToPinch()
{
    GestureMachine machine;
    machine.onTouchpadScroll(0.0F, 2.0F, false);

    const auto transition = machine.onPinch(GesturePhase::Begin, 0.0F, 0.0F, 1.0F);
    CHECK(transition.size() == 2);
    CHECK(transition[0].phase == GesturePhase::End);
    CHECK(transition[1].phase == GesturePhase::Begin);
    CHECK(machine.active());
}

void testUpdateReceivedWhileIdleStartsPinch()
{
    GestureMachine machine;
    const auto events = machine.onPinch(
        GesturePhase::Update, 1.0F, 2.0F, 0.9F, 0.25F, 0.75F);
    CHECK(events.size() == 2);
    CHECK(events[0] == TouchGesture{GesturePhase::Begin, 0.25F, 0.75F, 1.0F});
    CHECK(events[1] == TouchGesture{GesturePhase::Update, 1.0F, 2.0F, 0.9F});
    CHECK(machine.active());
}

void testFocusLossCancelsActiveGesture()
{
    GestureMachine machine;
    machine.onPinch(GesturePhase::Begin, 0.0F, 0.0F, 1.0F);

    const auto cancelled = machine.onFocusLost();
    CHECK(cancelled.size() == 1);
    CHECK(cancelled[0].phase == GesturePhase::Cancel);
    CHECK(!machine.active());
    CHECK(machine.onFocusLost().empty());
}

void testHeartbeatPreservesActiveGestureAndPinchScale()
{
    GestureMachine machine;
    machine.onTouchpadScroll(1.0F, 0.0F, false);

    const auto panHeartbeat = machine.heartbeat();
    CHECK(panHeartbeat.has_value());
    CHECK(*panHeartbeat == TouchGesture{GesturePhase::Update, 0.0F, 0.0F, 1.0F});

    machine.onPinch(GesturePhase::Update, 0.0F, 0.0F, 1.35F);
    const auto pinchHeartbeat = machine.heartbeat();
    CHECK(pinchHeartbeat.has_value());
    CHECK(*pinchHeartbeat == TouchGesture{GesturePhase::Update, 0.0F, 0.0F, 1.35F});

    machine.onFocusLost();
    CHECK(!machine.heartbeat().has_value());
}

void testNonFiniteInputCancelsActiveGesture()
{
    GestureMachine machine;
    machine.onTouchpadScroll(0.0F, 1.0F, false);

    const auto cancelled = machine.onTouchpadScroll(
        std::numeric_limits<float>::quiet_NaN(), 0.0F, false);
    CHECK(cancelled.size() == 1);
    CHECK(cancelled[0].phase == GesturePhase::Cancel);
    CHECK(!machine.active());
}

void run()
{
    testTouchpadPanLifecycle();
    testTouchpadPanCarriesItsStartAnchor();
    testPinchLifecycle();
    testPanTransitionsToPinch();
    testUpdateReceivedWhileIdleStartsPinch();
    testFocusLossCancelsActiveGesture();
    testHeartbeatPreservesActiveGestureAndPinchScale();
    testNonFiniteInputCancelsActiveGesture();
}

}

int main()
{
    try {
        run();
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
