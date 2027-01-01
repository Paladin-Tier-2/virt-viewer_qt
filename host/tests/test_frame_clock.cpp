#include "display/frame_clock.hpp"
#include "test_support.hpp"

namespace {

void testClusterCoalescing() {
    vqt::FrameClock clock;
    CHECK(clock.wait(99000, true, false).delayUs == 0);
    clock.presented(100000, 4167);
    CHECK(clock.wait(100050, true, false).delayUs == 0);
    CHECK(clock.wait(100900, true, false).delayUs == 0);
    CHECK(clock.wait(108400, true, false).delayUs == 0);
    CHECK(clock.wait(109200, true, false).delayUs == 0);

    const auto w1 = clock.wait(116750, true, false);
    CHECK(w1.delayUs == 1000);
    CHECK(w1.kind == vqt::WaitKind::Cluster);
    CHECK(clock.wait(117450, true, false).delayUs == 0);

    clock.presented(120835, 4167);
    const auto w2 = clock.wait(123900, true, false);
    CHECK(w2.delayUs == 1000);
    CHECK(w2.kind == vqt::WaitKind::Cluster);
    CHECK(clock.wait(125100, false, false).delayUs == 0);
    CHECK(clock.wait(132700, true, false).delayUs == 0);
    CHECK(clock.wait(199000, true, false).delayUs == 0); // stale for cluster

    clock.presented(200000, 16667);
    for (int i = 0; i < 10; ++i)
        CHECK(clock.wait(200010 + i * 8000, true, false).delayUs == 0);
    clock.presented(300000, 0);
    CHECK(clock.wait(300100, true, false).delayUs == 0);
}

void testSafePhasePassesThrough() {
    vqt::FrameClock clock;
    constexpr std::int64_t period = 4167;
    std::int64_t vb               = 100000;
    clock.presented(vb, period);

    // predSwap = now + 700 lands at vb + 1667 -> remToVb = 2500 us (well clear of 1500 us cutoff).
    for (int i = 0; i < 8; ++i) {
        const std::int64_t now = vb + i * period + 967;
        const auto w           = clock.wait(now, i % 2 == 0);
        CHECK(w.delayUs == 0);
        CHECK(w.kind == vqt::WaitKind::None);
        CHECK(!clock.phaseShifted());
    }
}

void testDangerPhaseEntersShiftAndTargetsPostVBlank() {
    vqt::FrameClock clock;
    constexpr std::int64_t period = 4167;
    clock.presented(100000, period);

    // Frame 1: predSwap = 102867 + 700 = 103567 -> remToVb = 600 us (1st danger frame, not yet
    // latched).
    const auto f1 = clock.wait(102867, false);
    CHECK(f1.delayUs == 0);
    CHECK(!clock.phaseShifted());

    // Frame 2: predSwap = 107034 + 700 = 107734 -> remToVb = 600 us -> latches and delays 600 + 350
    // = 950 us.
    const auto f2 = clock.wait(107034, false);
    CHECK(clock.phaseShifted());
    CHECK(f2.kind == vqt::WaitKind::Phase);
    CHECK(f2.delayUs == 950);
    CHECK((107034 + f2.delayUs + clock.swapLeadUs() - 100000) % period == 350);

    // Works identically for partial updates too.
    clock.presented(108334, period);
    const auto f3 = clock.wait(111201, true);
    CHECK(f3.kind == vqt::WaitKind::Phase);
    CHECK(f3.delayUs == 950);
}

void testHysteresisPreventsOscillationAtCutoffEdge() {
    vqt::FrameClock clock;
    constexpr std::int64_t period = 4167;
    clock.presented(100000, period);

    // Latch at remToVb = 700 us.
    CHECK(clock.wait(102767, false).delayUs == 0);
    CHECK(clock.wait(106934, false).delayUs == 1050);
    CHECK(clock.phaseShifted());

    // Jitter into 1600..2200 us (above 1500 enter, below 2250 exit) stays latched smoothly.
    clock.presented(108334, period);
    const auto j1 = clock.wait(108334 + period - 700 - 1600, false);
    CHECK(clock.phaseShifted());
    CHECK(j1.delayUs == 1950);

    const auto j2 = clock.wait(108334 + 2 * period - 700 - 2200, false);
    CHECK(clock.phaseShifted());
    CHECK(j2.delayUs == 2550);

    // Single-frame jitter across ExitSafeUs (remToVb = 2400 -> phaseSinceVb = 1767 > WrapSafeUs)
    // must keep shifting until 4 consecutive distinct safe frames unlatch, so it never collapses
    // onto the previous shifted frame's VBlank.
    const auto s1 = clock.wait(108334 + 3 * period - 700 - 2400, false);
    CHECK(s1.delayUs == 2750);
    CHECK(clock.phaseShifted());
    const auto jitterBack = clock.wait(108334 + 4 * period - 700 - 2100, false);
    CHECK(jitterBack.delayUs == 2450);
    CHECK(clock.phaseShifted());

    // Four sustained safe frames cleanly unlatch on the 4th frame.
    CHECK(clock.wait(108334 + 5 * period - 700 - 2500, false).delayUs == 2850);
    CHECK(clock.phaseShifted());
    CHECK(clock.wait(108334 + 6 * period - 700 - 2500, false).delayUs == 2850);
    CHECK(clock.phaseShifted());
    CHECK(clock.wait(108334 + 7 * period - 700 - 2500, false).delayUs == 2850);
    CHECK(clock.phaseShifted());
    const auto s4 = clock.wait(108334 + 8 * period - 700 - 2500, false);
    CHECK(s4.delayUs == 0);
    CHECK(!clock.phaseShifted());
}

void testSafeResumeAfterPause() {
    vqt::FrameClock clock;
    constexpr std::int64_t period = 16666;
    constexpr std::int64_t start  = 100000;
    clock.presented(start, period);
    auto waitBeforeVBlank = [&](int cycle, std::int64_t remaining) {
        return clock.wait(start + cycle * period - clock.swapLeadUs() - remaining, false);
    };

    CHECK(waitBeforeVBlank(1, 800).delayUs == 0);
    CHECK(waitBeforeVBlank(2, 800).kind == vqt::WaitKind::Phase);
    // Ordinary jitter during a continuous 60 Hz stream still needs hysteresis.
    CHECK(waitBeforeVBlank(3, 2400).kind == vqt::WaitKind::Phase);
    // A pause alone does not make a swap near the cutoff safe.
    CHECK(waitBeforeVBlank(7, 800).kind == vqt::WaitKind::Phase);
    // With four cycles between frames, a safe swap cannot collide with the previous one.
    CHECK(waitBeforeVBlank(11, 2400).delayUs == 0);
    CHECK(!clock.phaseShifted());
    CHECK(waitBeforeVBlank(12, 1900).delayUs == 0);
}

void testWraparoundAcrossVBlankIsContinuous() {
    vqt::FrameClock clock;
    constexpr std::int64_t period = 4167;
    clock.presented(100000, period);

    // Latch at remToVb = 500 us.
    CHECK(clock.wait(102967, false).delayUs == 0);
    CHECK(clock.wait(107134, false).delayUs == 850);
    CHECK(clock.phaseShifted());

    // Drift smoothly across VBlank: -100 us, 0 us, +150 us, +350 us, +500 us, +600 us, +700 us.
    const auto beforeVb = clock.wait(100000 + 3 * period - 700 - 100, false);
    CHECK(beforeVb.delayUs == 450);

    const auto atVb = clock.wait(100000 + 4 * period - 700, false);
    CHECK(atVb.delayUs == 350);

    const auto after150 = clock.wait(100000 + 5 * period - 700 + 150, false);
    CHECK(after150.delayUs == 200);
    CHECK(clock.phaseShifted());

    // Past +350 us (phaseSinceVb <= WrapSafeUs): delay drops to 0 immediately with no VBlank jump,
    // then unlatches on the 4th safe frame.
    const auto after350 = clock.wait(100000 + 6 * period - 700 + 350, false);
    CHECK(after350.delayUs == 0);
    CHECK(clock.phaseShifted());
    CHECK(clock.wait(100000 + 7 * period - 700 + 500, false).delayUs == 0);
    CHECK(clock.phaseShifted());
    CHECK(clock.wait(100000 + 8 * period - 700 + 600, false).delayUs == 0);
    CHECK(clock.phaseShifted());
    CHECK(clock.wait(100000 + 9 * period - 700 + 700, false).delayUs == 0);
    CHECK(!clock.phaseShifted());
}

void testRegionCJitterWhileShiftedDoesNotAddFullPeriod() {
    vqt::FrameClock clock;
    constexpr std::int64_t period = 4167;
    clock.presented(100000, period);

    CHECK(clock.wait(102767, false).delayUs == 0);
    CHECK(clock.wait(106934, false).delayUs == 1050);
    CHECK(clock.phaseShifted());

    // One delayed frame lands at +500 us after VBlank: must paint immediately (0), not wait ~4 ms.
    const auto late = clock.wait(100000 + 3 * period - 700 + 500, false);
    CHECK(late.delayUs == 0);
    CHECK(clock.phaseShifted());

    // Next normal frame returns to danger zone and stays shifted.
    const auto back = clock.wait(100000 + 4 * period - 700 - 700, false);
    CHECK(back.delayUs == 1050);
    CHECK(clock.phaseShifted());

    // Three safe frames before a pause must not count towards the next streak.
    for (int cycle = 5; cycle <= 7; ++cycle)
        CHECK(clock.wait(100000 + cycle * period - 700 + 500, false).delayUs == 0);
    CHECK(clock.phaseShifted());

    // Resuming just past VBlank still belongs to the same cutoff window.
    CHECK(clock.wait(100000 + 20 * period - 700 + 500, false).delayUs == 0);
    CHECK(clock.phaseShifted());
    CHECK(clock.wait(100000 + 21 * period - 700 - 700, false).delayUs == 1050);
}

void testClusterSubFramesDoNotDoubleCountPhaseStreaks() {
    vqt::FrameClock clock;
    constexpr std::int64_t period = 4167;
    clock.presented(100000, period);

    // Two partial updates 400 us apart in the same frame must count as one frame for phase entry.
    CHECK(clock.wait(102767, true).delayUs == 0);
    CHECK(clock.wait(103167, true).delayUs == 0);
    CHECK(!clock.phaseShifted());

    // Distinct next frame triggers the shift.
    const auto next = clock.wait(106934, true);
    CHECK(clock.phaseShifted());
    CHECK(next.kind == vqt::WaitKind::Phase);
    CHECK(next.delayUs == 1050);
}

void testSwapLeadAdaptationAndOutlierRejection() {
    vqt::FrameClock clock;
    CHECK(clock.swapLeadUs() == 700);

    // Reject GPU stall spikes and bogus tiny durations.
    clock.swapped(5000);
    clock.swapped(50);
    CHECK(clock.swapLeadUs() == 700);

    // Converge toward 1100 us on sustained normal leads.
    for (int i = 0; i < 32; ++i)
        clock.swapped(1100);
    CHECK(clock.swapLeadUs() >= 1050);
    CHECK(clock.swapLeadUs() <= 1100);
}

void testRefreshChangesStaleAndOptOut() {
    vqt::FrameClock clock;
    // 60 Hz panel still steers out of KWin's 1.5 ms pre-VBlank cutoff.
    clock.presented(100000, 16667);
    CHECK(clock.wait(115167, false).delayUs == 0); // predSwap = 115867 -> rem = 800
    const auto w60 = clock.wait(131834, false);
    CHECK(clock.phaseShifted());
    CHECK(w60.kind == vqt::WaitKind::Phase);
    CHECK(w60.delayUs == 1150);

    // Refresh change resets phase latch.
    clock.presented(150000, 2778); // 360 Hz
    CHECK(!clock.phaseShifted());
    // 360 Hz scaled enterUs = 2778*36/100 = 1000, postUs = 277.
    CHECK(clock.wait(150000 + 2778 - 700 - 500, false).delayUs == 0);
    const auto w360 = clock.wait(150000 + 2 * 2778 - 700 - 500, false);
    CHECK(clock.phaseShifted());
    CHECK(w360.delayUs == 777);

    // Stale > 250 ms resets latch and returns 0.
    CHECK(clock.wait(500000, false).delayUs == 0);
    CHECK(!clock.phaseShifted());

    // Opt-out (phasePacing = false) never latches.
    clock.presented(600000, 4167);
    CHECK(clock.wait(602767, false, false).delayUs == 0);
    CHECK(clock.wait(606934, false, false).delayUs == 0);
    CHECK(!clock.phaseShifted());

    // Non-vsync (refresh == 0) resets and returns 0.
    clock.presented(620000, 0);
    CHECK(clock.wait(622767, false).delayUs == 0);
    CHECK(!clock.phaseShifted());
}

} // namespace

int main() {
    testClusterCoalescing();
    testSafePhasePassesThrough();
    testDangerPhaseEntersShiftAndTargetsPostVBlank();
    testHysteresisPreventsOscillationAtCutoffEdge();
    testSafeResumeAfterPause();
    testWraparoundAcrossVBlankIsContinuous();
    testRegionCJitterWhileShiftedDoesNotAddFullPeriod();
    testClusterSubFramesDoNotDoubleCountPhaseStreaks();
    testSwapLeadAdaptationAndOutlierRejection();
    testRefreshChangesStaleAndOptOut();
}
