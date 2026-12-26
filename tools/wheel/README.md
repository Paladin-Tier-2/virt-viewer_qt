# Physical mouse wheel experiment

## Try the installed QEMU with the experimental viewer

Close any other viewer for this domain first. The viewer uses its normal
single-instance lock and reads the usual viewer.ini. It may start the configured
domain if it is stopped. Run one command at a time from this worktree.

```sh
./tools/wheel/wheel-test.sh
```

Wheel events are forwarded immediately. Gain defaults to 1.0 and can be
set with `--mouse-scroll-gain` or `mouse/scroll_gain` in viewer.ini.
Each axis retains fractional units until the transport can represent them.

On a QEMU advertising `org.qemu.Display1.Mouse.Scroll(ii)`, the viewer sends
signed distances in 1/120 detents, with vertical sign converted to QEMU's
positive-down convention. The method indicates transport support only.
Without it, the viewer sends button pairs for whole detents.
Native touchpad events continue through the original Precision Touchpad handler.

The script prints the capture directory under build/. Each `wheel` line
contains the host monotonic time in microseconds, Qt source time in
milliseconds, raw X/Y angle deltas and route. Each `sent` line records the
dispatch time and scaled X/Y distances in Qt units before D-Bus submission.
A legacy pair of press/release calls represents one detent. A dispatch can
contain multiple detents. The summary shows median and maximum gaps, net
distance and total absolute travel. Use one continuous sweep per capture to
keep pauses out of the gap statistics.

To measure Windows message delivery, run `tools/wheel/windows.ps1` in Windows
PowerShell in a test guest. Scroll over the small window and close it to print
CSV with guest microseconds, axis and signed WM_MOUSEWHEEL or WM_MOUSEHWHEEL
delta. It only handles messages sent to its window. Compare intervals and
distances across logs. The clocks have different origins and cannot measure
one-way latency by subtraction. An application can accumulate small deltas
before it scrolls.

## First scroll after idle

Windows can suspend the dedicated `usb-mouse,wheel-only=on` device between
scrolls. If the first detents arrive in a burst, run the following in an
elevated Windows PowerShell from the repository root in the guest.

```powershell
.\tools\wheel\wheel-power.ps1 active
```

This disables selective suspend for the single QEMU USB Mouse and restarts
that device. Use `status` to check the setting (0 keeps it active) or
`default` to restore QEMU's setting of 1. Leave the tablet and touchpad as
configured. Use this only when the QEMU USB Mouse is the dedicated wheel.

## Separate mouse input from document motion

[Qt Wayland](https://github.com/qt/qtbase/blob/v6.11.2/src/plugins/platforms/wayland/qwaylandwindow.cpp#L1247)
can label every wheel event with the same seat device. The
[axis source](https://github.com/qt/qtbase/blob/v6.11.2/src/plugins/platforms/wayland/qwaylandinputdevice.cpp#L1131)
distinguishes wheels from continuous finger input. The viewer routes
unsynthesized, angle-only Wayland events without a scroll phase to the
mouse path even when the primary device is called a touchpad.

Open wheel-motion.html locally in both browsers at the same zoom. It starts
mid-page so either direction works. Make isolated flicks, leaving two seconds
between them. A passive listener records browser wheel delivery. The chart
estimates page speed from changes in scroll position. The stop time is the last position change, relative to the final
browser wheel event. These are browser animation samples. They cannot
establish when the host compositor displayed each frame. Reload to reset.

## Exercise both transports without a Windows disk

Use the `qemu/` submodule on `baseline/dbus-refresh-8ms`. Build from
the viewer checkout with the normal viewer and QEMU dependencies available.

```sh
mkdir -p qemu/build
(
  cd qemu/build
  ../configure --prefix="$PWD/install" --target-list=x86_64-softmmu \
      --enable-kvm --enable-dbus-display --enable-opengl --enable-virglrenderer \
      --enable-spice --disable-werror --disable-docs --disable-debug-info
  ninja -j8 qemu-system-x86_64
)
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
ninja -C build -j5 all wheel_probe
ctest --test-dir build --output-on-failure
tools/wheel/initramfs.sh
```

The diskless tests need KVM, a readable Fedora kernel with built-in USB HID
and xHCI, its matching virtio_input module, a static C runtime and cpio.
They launch a networkless guest with a temporary QMP socket. Each run stores
settings.json, qt.log and guest.log in a new directory under build/.

```sh
python3 tools/wheel/run.py tablet --qemu /opt/qemu-ptp/bin/qemu-system-x86_64
python3 tools/wheel/run.py tablet
python3 tools/wheel/run.py mouse
python3 tools/wheel/run.py wheel
python3 tools/wheel/run.py wheel --period 32 --detents --gain 2
python3 tools/wheel/run.py wheel --live --gain 2
```

The mouse target selects the standard USB mouse instead of the tablet.
Both USB targets record descriptors and reports in mouse.pcap.
The default sequence exercises both directions on both axes.
The detent sequence reverses direction after 32 clicks. Live mode forwards
only wheel events over a dedicated Qt window for up to 90 seconds. Scripted
tablet and wheel runs check absolute movement and clicks on VirtIO. At 1×
and 2× the tests check net distance and total travel on each supported axis.
The Scroll route also checks the exact sequence of dispatched pairs. Guest event
lines contain monotonic microseconds, device index, evdev type, code and
value. The analyzer prefers high-resolution codes 11 and 12 over their
coarse duplicates 8 and 6.

## Device and protocol choices

The [v2 QEMU series](https://www.mail-archive.com/qemu-devel@nongnu.org/msg1239068.html)
provides the input event and enhanced USB HID implementation in patches 1
and 4–8. The local D-Bus adapter replaces the GTK and SDL frontend changes.
QEMU's [VirtIO input device](https://gitlab.com/qemu-project/qemu/-/blob/master/hw/input/virtio-input-hid.c)
converts vertical buttons to whole REL_WHEEL steps. It has no matching
horizontal or high-resolution tablet path. The earlier
[event queue fix](https://gitlab.com/qemu-project/qemu/-/commit/57094547df)
addresses incomplete batches. It does not add finer wheel units.

The experimental `-device usb-mouse,wheel-only=on` uses the
[high-speed USB configuration](https://gitlab.com/qemu-project/qemu/-/commit/58e4fee2)
on xHCI with a 1 ms polling interval. The tablet retains motion and button
ownership. High-resolution delivery requires the guest to enable the HID
resolution multiplier. Method discovery alone indicates transport support.
Without an enhanced device, QEMU converts accumulated distances to legacy
detents. Use the wheel target for fine input tests. Only the wheel-only
device uses the enhanced descriptor and extra wheel migration state. Keep this build
separate from saved or running production guests.


## Replay a physical wheel trace

In a Wayland session where Qt reports a touchpad as the primary pointer,
use `--replay` with QEMU builds that include usb-ptp. Each input line holds
elapsed milliseconds and signed vertical angle units, separated by whitespace.
Use ascending timestamps up to 90 seconds. For example, a short flick can
contain `0 -120`, `15 -120` and `25 -120` on separate lines.

```sh
python3 tools/wheel/run.py tablet --replay build/flick.txt --gain 2 --qemu /opt/qemu-ptp/bin/qemu-system-x86_64
```

The test attaches a dedicated touchpad socket inside its temporary directory.
It verifies every input took the mouse route. The analyzer splits flicks after
250 ms of silence and compares Qt and guest durations within their own clocks.
The change in duration measures how much the input spread out. Absolute latency requires synchronized clocks.
