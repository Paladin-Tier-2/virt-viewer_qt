"""Summarize input clocks independently. Only compare distances across clocks."""
from itertools import pairwise
from pathlib import Path
from statistics import median
import sys


def describe(label, samples):
    if not samples:
        print(f"{label}: no samples")
        return
    gaps = [(b[0] - a[0]) / 1000 for a, b in pairwise(samples)]
    total = sum(v for _, v in samples)
    distance = sum(abs(v) for _, v in samples)
    print(f"{label}: {len(samples)} reports, net {total}, travel {distance}", end="")
    if gaps:
        print(f", gaps median {median(gaps):.2f} ms, max {max(gaps):.2f} ms", end="")
    print()


def flicks(samples):
    groups = []
    for t, delta in samples:
        if not groups or t - groups[-1][-1][0] > 250_000:
            groups.append([])
        groups[-1].append((t, delta))
    return groups


def flick_summary(raw, dispatched, guest):
    # Compare durations within each clock. Only Qt and dispatch share an epoch.
    inputs, sends, arrivals = map(flicks, (raw, dispatched, guest))
    if not inputs or len(inputs) != len(sends):
        return
    tails = [(s[-1][0] - r[-1][0]) / 1000 for r, s in zip(inputs, sends)]
    noun = "flick" if len(tails) == 1 else "flicks"
    print(f"  {len(tails)} {noun}, last Qt to final dispatch: "
          f"median {median(tails):.3f} ms, max {max(tails):.3f} ms")
    if len(inputs) == len(arrivals):
        spans = [(a[-1][0] - a[0][0] - (r[-1][0] - r[0][0])) / 1000
                 for r, a in zip(inputs, arrivals)]
        print(f"  Guest minus Qt flick duration: median {median(spans):.2f} ms, "
              f"max {max(spans):.2f} ms")


def analyze(run, device=None, gain=1):
    qt = (run / "qt.log").read_text().splitlines()
    route = next((row.split()[-1] for row in qt if row.startswith(("route ", "wheel "))), "unknown")
    sent = [list(map(int, row.split()[1:])) for row in qt if row.startswith("sent ")]
    events = [list(map(int, row.split()[1:5])) for row in qt if row.startswith("wheel ")]
    log = run / "guest.log"
    guest = log.read_text(errors="replace").splitlines() if log.exists() else []
    received = [tuple(map(int, row.split()[1:])) for row in guest if row.startswith("EVENT ")]
    print(f"Qt route {route}, {len(events)} samples")
    if not events:
        raise SystemExit("No Qt wheel events recorded")
    if device and route == "scroll" and gain in (1, 2):
        expected_pairs = [(x * gain, y * gain) for _, _, x, y in events if x or y]
        if [(x, y) for _, x, y in sent] != expected_pairs:
            raise SystemExit("Scroll dispatch changed the wheel sample sequence")
    for axis, idx, fine, coarse in [("vertical", 3, 11, 8), ("horizontal", 2, 12, 6)]:
        raw = [(e[0], e[idx]) for e in events if e[idx]]
        if not raw:
            continue
        describe(f"Qt {axis}", raw)
        print("  Qt deltas", sorted({v for _, v in raw})[:20])
        dispatched = [(e[0], e[idx-1]) for e in sent if e[idx-1]]
        if dispatched:
            describe(f"D-Bus {axis}", dispatched)
        if not guest and device is None:
            flick_summary(raw, dispatched, [])
            continue
        for code, unit in [(fine, 1), (coarse, 120)]:
            samples = [(t, v * unit) for t, _, kind, c, v in received if kind == 2 and c == code]
            if samples:
                break
        describe(f"Guest {axis} (evdev {code})", samples)
        flick_summary(raw, dispatched, samples)
        if device and gain in (1, 2):
            expected = sum(v for _, v in raw) * gain
            travel = sum(abs(v) for _, v in raw) * gain
            if device in ("tablet", "mouse") and idx == 2:
                expected = travel = 0  # Both legacy devices are vertical only.
            if expected != sum(v for _, v in samples):
                raise SystemExit(f"{axis} distance mismatch, expected {expected}")
            if sum(abs(v) for _, v in samples) != travel:
                raise SystemExit(f"{axis} total travel mismatch")
            if travel and device == "wheel" and code != fine:
                raise SystemExit("Missing high-resolution reports")
    if device in ("tablet", "wheel"):
        tablet = next(int(row.split()[1]) for row in guest
                      if row.startswith("DEVICE ") and "Virtio Tablet" in row)
        pointer = [(kind, code, v) for _, dev, kind, code, v in received if dev == tablet]
        if not (any(kind == 3 for kind, _, _ in pointer)
                and (1, 272, 1) in pointer and (1, 272, 0) in pointer):
            raise SystemExit("Missing absolute position or click on the tablet")


if __name__ == "__main__":
    for directory in sys.argv[1:]:
        analyze(Path(directory))
