#!/usr/bin/env python3
"""Compare scroll event delivery and compositor cadence on a monotonic timeline."""
import argparse
from collections import Counter, defaultdict
from itertools import pairwise
from math import ceil
from statistics import median


def report(label, values):
    if not values:
        return
    data = sorted(values)
    stats = (median(data), data[ceil(.95 * len(data)) - 1],
             data[ceil(.99 * len(data)) - 1], data[-1])
    print(f"{label:28} {len(data):6}" + "".join(f"{n / 1000:9.2f}" for n in stats))


def analyze(lines):
    events = defaultdict(list)
    frames = defaultdict(dict)
    for line in lines:
        if not line.startswith("vqt-frame "):
            continue
        _, t, frame, kind, value, extra = line.split()
        record = int(t), int(value), int(extra)
        events[kind].append(record)
        if frame != "0":
            frames[frame][kind] = record

    if not events["wheel"]:
        print("No wheel events recorded.")
        return
    # Compare only intervals within the same continuous gesture. Include
    # stalls within the gesture, exclude idle time and post-release inertia.
    runs = []
    for t, stamp, delta in events["wheel"]:
        if not delta:
            continue
        if not runs or t - runs[-1][-1][0] > 150000:
            runs.append([])
        runs[-1].append((t, stamp))
    spans = [(r[0][0], r[-1][0]) for r in runs if len(r) >= 3]
    if not spans:
        print("No continuous scroll samples.")
        return

    def intervals(times):
        it = iter(sorted(times))
        t = next(it, None)
        for start, end in spans:
            prev = None
            while t is not None and t <= end:
                if t >= start:
                    if prev is not None:
                        yield t - prev
                    prev = t
                t = next(it, None)

    print("Gaps and durations (ms)           n   median      p95      p99      max")
    report("Wheel source timestamps", [1000 * (b[1] - a[1]) for r in runs if len(r) >= 3
                                       for a, b in pairwise(r) if b[1] >= a[1] > 0])
    report("Qt wheel delivery", [b[0] - a[0] for r in runs if len(r) >= 3
                                 for a, b in pairwise(r)])
    moves = []
    previous = None
    for t, x, y in events["contact"]:
        if previous != (x, y):
            moves.append(t)
        previous = x, y
    report("PTP contact changes", list(intervals(moves)))
    for kind, title in [("written", "PTP socket writes"), ("button", "Wheel button dispatch"), ("arrival", "DMA-BUF batch arrivals"),
                        ("captured", "Snapshots"), ("paint", "Qt paints"),
                        ("swapped", "Qt swaps")]:
        report(title, list(intervals(t for t, _, _ in events[kind])))
    active = [f for f in frames.values() if "arrival" in f and
              any(a <= f["arrival"][0] <= b for a, b in spans)]
    # Follow the same two frame IDs across stages. Using the receive time
    # of the Wayland event would include callback dispatch jitter.
    visible = sorted((f["presented"][1], frame, f) for frame, f in frames.items()
                     if "arrival" in f and "presented" in f and f["presented"][1])
    transitions = []
    for (t1, _, f1), (t2, frame, f2) in pairwise(visible):
        if not any(a <= f1["arrival"][0] <= f2["arrival"][0] <= b for a, b in spans):
            continue
        source = f2["arrival"][0] - f1["arrival"][0]
        swap = (f2["swapped"][0] - f1["swapped"][0]
                if "swapped" in f1 and "swapped" in f2 else None)
        transitions.append((frame, source, swap, t2 - t1))
    gaps = [item[3] for item in transitions]
    report("Visible frame source gaps", [item[1] for item in transitions])
    report("Wayland presentations", gaps)
    if not gaps:
        print("No comparable monotonic presentation timestamps.")
    else:
        normal = median(gaps)
        deviation = [abs(g - normal) for g in gaps]
        report("Absolute gap deviation", deviation)
        print(f"Presentation gaps above 1.5 × median ({1.5 * normal / 1000:.2f} ms)"
              f"    {sum(g > 1.5 * normal for g in gaps)} / {len(gaps)}")
        print("Most uneven gaps between matching frames (ms)")
        print("     frame   source     swap  present   change")
        for frame, source, swap, gap in sorted(
                transitions, key=lambda x: abs(x[3] - normal), reverse=True)[:5]:
            swapped = f"{swap / 1000:9.2f}" if swap is not None else "        -"
            print(f"{frame:>10}{source / 1000:9.2f}{swapped}{gap / 1000:9.2f}"
                  f"{(gap - source) / 1000:+9.2f}")
    for start, end in [("arrival", "capture"), ("capture", "captured"),
                       ("captured", "reply"), ("captured", "paint"),
                       ("paint", "swapped"), ("arrival", "presented")]:
        samples = []
        for f in active:
            if start in f and end in f:
                finish = f[end][1 if end == "presented" else 0]
                if finish:
                    samples.append(finish - f[start][0])
        report(f"{start} to {end}", samples)
    counts = Counter(k for f in active for k in f)
    print("Active batches", len(active), "superseded before compose", counts["superseded"],
          "discarded by compositor", counts["discarded"], "presented", counts["presented"])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("logs", nargs="+", type=argparse.FileType("r"))
    for log in parser.parse_args().logs:
        print(log.name)
        analyze(log)
