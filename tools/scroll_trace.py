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
    stats = (
        median(data),
        data[ceil(0.95 * len(data)) - 1],
        data[ceil(0.99 * len(data)) - 1],
        data[-1],
    )
    print(f"{label:28} {len(data):6}" + "".join(f"{n / 1000:9.2f}" for n in stats))


def analyze(lines):
    events = defaultdict(list)
    frames = defaultdict(dict)
    received = {}
    for line in lines:
        if not line.startswith("vqt-frame "):
            continue
        _, t, frame, kind, value, extra = line.split()
        record = int(t), int(value), int(extra)
        events[kind].append(record)
        if kind == "received":
            received[record[1:]] = record
        if kind == "present" and record[1:] in received:
            frames[frame]["received"] = received.pop(record[1:])
        if frame != "0":
            frames[frame][kind] = record

    # Keep input types separate for delivery statistics. Combine timestamps
    # only for selecting active windows, excluding synthetic PTP keepalives.
    wheel = [(t, stamp) for t, stamp, delta in events["wheel"] if delta]
    activity = [t for t, _ in wheel]
    activity.extend(t for kind in ("contact", "drag") for t, _, _ in events[kind])
    if not activity:
        print("No wheel events, contacts or drags recorded.")
        return
    runs = []
    for t in sorted(activity):
        if not runs or t - runs[-1][-1] > 150000:
            runs.append([])
        runs[-1].append(t)
    spans = [(r[0], r[-1]) for r in runs if len(r) >= 3]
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
    report(
        "Wheel source timestamps",
        [
            1000 * (b[1] - a[1])
            for a, b in pairwise(wheel)
            if b[0] - a[0] <= 150000 and b[1] >= a[1] > 0
        ],
    )
    for kind, title in [
        ("wheel", "Qt wheel delivery"),
        ("wheel-send", "Wheel forwarding"),
        ("drag", "Pointer drags"),
        ("evdev-sync", "Raw touchpad sync"),
        ("contact", "PTP contact writes"),
        ("written", "PTP socket writes"),
        ("button", "Wheel button dispatch"),
        ("received", "DMABUF3 callbacks"),
        ("arrival", "DMA-BUF batch dispatch"),
        ("captured", "Snapshots"),
        ("paint", "Qt paints"),
        ("compose", "Qt composition"),
        ("swapped", "Qt swaps"),
    ]:
        report(title, list(intervals(t for t, _, _ in events[kind])))
    active = [
        f
        for f in frames.values()
        if "arrival" in f and any(a <= f["arrival"][0] <= b for a, b in spans)
    ]
    # Follow the same two frame IDs across stages. Using the receive time
    # of the Wayland event would include callback dispatch jitter.
    visible = sorted(
        (f["presented"][1], frame, f)
        for frame, f in frames.items()
        if "arrival" in f and "presented" in f and f["presented"][1]
    )
    transitions = []
    for (t1, _, f1), (t2, frame, f2) in pairwise(visible):
        if not any(a <= f1["arrival"][0] <= f2["arrival"][0] <= b for a, b in spans):
            continue
        source = f2["arrival"][0] - f1["arrival"][0]
        swap = (
            f2["swapped"][0] - f1["swapped"][0]
            if "swapped" in f1 and "swapped" in f2
            else None
        )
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
        print(
            f"Presentation gaps above 1.5 × median ({1.5 * normal / 1000:.2f} ms)"
            f"    {sum(g > 1.5 * normal for g in gaps)} / {len(gaps)}"
        )
        print("Most uneven gaps between matching frames (ms)")
        # Older traces and one-finger syncs have no two-finger distance sample.
        steps = [(t, um) for t, um, active_pad in events["evdev-sync"] if active_pad]
        print(
            "     frame   source     swap  present   change"
            + ("   PTP mm" if steps else "")
        )
        for frame, source, swap, gap in sorted(
            transitions, key=lambda x: abs(x[3] - normal), reverse=True
        )[:5]:
            swapped = f"{swap / 1000:9.2f}" if swap is not None else "        -"
            travel = ""
            if steps:
                end = frames[frame]["arrival"][0]
                moves = [um for t, um in steps if end - source < t <= end]
                travel = f"{sum(moves) / 1000:9.2f}" if moves else "        -"
            print(
                f"{frame:>10}{source / 1000:9.2f}{swapped}{gap / 1000:9.2f}"
                f"{(gap - source) / 1000:+9.2f}{travel}"
            )
    for start, end in [
        ("received", "arrival"),
        ("arrival", "capture"),
        ("capture", "captured"),
        ("captured", "reply"),
        ("captured", "paint"),
        ("paint", "compose"),
        ("compose", "swapped"),
        ("swapped", "presented"),
        ("arrival", "presented"),
    ]:
        samples = []
        for f in active:
            if start in f and end in f:
                finish = f[end][1 if end == "presented" else 0]
                if finish:
                    samples.append(finish - f[start][0])
        report(f"{start} to {end}", samples)
    counts = Counter(k for f in active for k in f)
    print(
        "Active batches",
        len(active),
        "superseded before compose",
        counts["superseded"],
        "discarded by compositor",
        counts["discarded"],
        "presented",
        counts["presented"],
    )


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("logs", nargs="+", type=argparse.FileType("r"))
    for log in parser.parse_args().logs:
        print(log.name)
        analyze(log)
