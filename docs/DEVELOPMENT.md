# Development Guide

## Submodules

The graphics and input stack uses four Git submodules:


| Submodule | Branch | Role |
|---|---|---|
| `qemu/` | `baseline/dbus-refresh-8ms` | Venus, DMABUF3, 8 ms D-Bus refresh, high-res wheel, integrated PTP |
| `yttrium-virtio-gpu/` | `yttrium-wddm2` | Windows WDDM kernel driver (`viogpu3d.sys`, up to 240 Hz) |
| `virtio-win-mesa/` | `yttrium-experimental` | Windows D3D10/11 user-mode driver (`viogpu_d3d10.dll`); see `virtio-win-mesa/src/gallium/winsys/yttrium/gdi/BUILDING.md` |
| `qemu-usb-ptp/` | `main` | Authoritative USB Precision Touchpad source, descriptor generator, tests, XML helper |

```sh
git submodule update --init
```

Commit and push inside each submodule independently, keep build outputs in each
submodule's gitignored `build/`, then bump pinned commits in `virt-viewer_qt`.

## Build and test

```sh
cmake --build build
ctest --test-dir build --output-on-failure
cmake --install build --prefix "$HOME/.local"
```

## PTP sync

Do not edit `qemu/hw/usb/{dev-ptp.c,ptp-protocol.h,ptp-descriptor.h}` directly. This is because `qemu/` carries an integrated copy in `qemu/hw/usb/{dev-ptp.c,ptp-protocol.h,ptp-descriptor.h}` so the production QEMU binary includes `-device usb-ptp` out of the box.
Make changes in `qemu-usb-ptp/`, test, commit, push, then sync:

```sh
python3 -m unittest discover -s qemu-usb-ptp/tools -v
python3 qemu-usb-ptp/tools/install_qemu_ptp.py --replace qemu
```
Commit the synced copy in `qemu/` and bump both submodule pointers.

## Source layout

I have kept `main.cpp` and `unique_fd.hpp` at `host/src/` root and `host/tests/` flat. I have split it to also host & guest files.

| Directory | Responsibility |
|---|---|
| `host/src/app/` | Lifecycle, launch options, sessions, single-instance lock, main window |
| `host/src/display/` | Display widget, OpenGL/EGL, DMA-BUF pool, scanout, frame pacing/fences, presentation feedback |
| `host/src/input/` | Keyboard, mouse wheel, gestures, native PTP input/protocol |
| `host/src/vm/` | QEMU D-Bus client, protocol helpers, libvirt FD lookup, Venus init |
| `host/src/clipboard/` | Bridge client and clipboard wire protocol |
| `host/tests/` | Host tests |
| `guest/` | Windows clipboard agent |

## clangd

`.clangd` points to the gitignored `build/compile_commands.json`:

```sh
cmake -S . -B build -G Ninja -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
clangd --check=host/src/main.cpp
clangd --check=host/src/display/display_widget.cpp
```

## Diagnostics

### Presentation overlay

Press F10 to toggle the Wayland presentation overlay. It shows FPS, average and maximum frame time over the last 100 intervals, with orange bars marking gaps longer than 1.5 refresh periods. The rolling history resets after a gap of at least 500 ms or a refresh period change.

Each F10 session saves a presentation feedback CSV and a matching `.csv.trace` to `~/.cache/virt-viewer-qt/frames/` (or under `$XDG_CACHE_HOME`). F10 logs both files together automatically without requiring `VQT_FRAME_TRACE=1`, which separately enables terminal tracing. In the CSV, subtract consecutive distinct positive `presented_us` timestamps to get frame intervals in microseconds. Discarded frames have a separate flag and no presentation timestamp.

The `.csv.trace` records input activity, DMA-BUF arrivals, snapshot submission, fence replies, Qt paint/composition/swap and Wayland feedback. The first timestamp on each line is the viewer's monotonic event time in microseconds, and the `presented` value is the compositor's presentation time. Run `scroll_trace.py` on the trace file to compare matching frames during active input.

```sh
python3 tools/scroll_trace.py PATH.csv.trace
```

### Continuous scrolling

Compositor timestamps require matching Qt Gui QPA headers, a C compiler, `wayland-client`, `wayland-protocols`, and `wayland-scanner`.

For unpacked Qt headers, set `-DVQT_QPA_INCLUDE` to the versioned QtGui directory containing `qpa/qplatformnativeinterface.h`. Check for `Wayland presentation feedback enabled` during configuration. Disable with `-DVQT_WAYLAND_PRESENTATION=OFF`.

Close the existing viewer for the target domain first (single instance per URI and domain).

```sh
./tools/scroll-test.sh
VQT_FRAME_PACING=0 ./tools/scroll-test.sh
```

Both commands use the existing viewer settings and VM startup behaviour. The second disables frame pacing without changing damage handling or synchronization.

Use the same display, window size and content for each run. Close the viewer after each pass.

The wrapper prints a report and saves a private log under `build/`, containing `vqt-frame` entries for event timestamps, scroll deltas, virtual contact coordinates and frame IDs.

Compare saved runs (Python 3.10+):

```sh
python3 tools/scroll_trace.py build/scroll-*.log
```

Direct viewer launches require `VQT_FRAME_TRACE=1` to enable terminal tracing.

### Reading a trace

Scroll groups contain at least three nonzero wheel deltas with delivery gaps no greater than 150 ms. Longer pauses split runs, potentially excluding long freezes.

| Event | Meaning |
|---|---|
| `wheel` | Qt scroll event |
| `contact` | Virtual PTP contact report |
| `written` | Socket write notification |
| `arrival` | First QEMU damage notification in a batch |
| `capture` | Capture begins after gathering damage |
| `captured` | GPU read submitted |
| `reply` | Shared-buffer read completed and QEMU acknowledged |
| `swapped` | Qt frame swap |
| `presented` | Wayland compositor presentation |

Compare source timestamps, Qt delivery, moving contacts and socket writes to identify input timing irregularities. Socket writes include keepalives and do not establish when Windows processed the USB reports.

For synchronous capture, the buffer read completes within `capture`.

The viewer accumulates damage in an owned GPU texture. Repeated, closely spaced partial captures can defer painting by up to one timer millisecond, although GUI stalls may extend this delay. A new capture or compositor callback can trigger painting earlier. Superseded snapshots still contribute pixels. Frame pacing does not delay producer acknowledgement until screen refresh. Missing or stale presentation feedback disables the pacing timer.

For uneven frame intervals, compare source, swap and presentation timestamps using the same pair of visible frame IDs.

The reported spacing change is presentation spacing minus source spacing. Positive values indicate that frames spread apart; negative values indicate that they moved closer together.

Look for missed refresh intervals and long gaps followed by short ones. Individual input events are not attributed to specific guest frames, and compositor timestamps do not measure pixel movement or physical panel response.

### GPU probe without a VM

Requires GBM development headers. Select the render node corresponding to the viewer GPU. The final argument specifies the producer interval in milliseconds.

```sh
cmake --build build --target scroll_probe
VQT_FRAME_TRACE=1 VQT_PROBE_BURST=1 build/scroll_probe /dev/dri/renderD128 8 2>build/probe.log
python3 tools/scroll_trace.py build/probe.log
```

The probe samples a static 2560×1440 DMA-BUF through the viewer widget and sends synthetic touchpad events to a private socket sink. The two streams are independent.

Burst mode sends two half-frame updates separated by a GPU fence. Omit `VQT_PROBE_BURST` for full-frame updates.

The probe bypasses QEMU and Windows, isolating the host presentation pipeline.

See [accelerated-display.md](accelerated-display.md) for graphics architecture and configuration, and [tools/wheel](../tools/wheel/README.md) for the diskless wheel test harness.

## Updating the Windows clipboard agent

### From Linux

Start Windows through the installed viewer (Meta+O) and sign in. The host
needs Python 3, the libvirt Python bindings including libvirt_qemu and permission
to use the QEMU Guest Agent on qemu:///system. The guest needs QEMU Guest
Agent, Windows PowerShell, the .NET Framework 4 compiler and the existing
enabled VQT-M3-Agent logon task. Use a trusted checkout. The guest agent runs
the build commands with system privileges.

~~~sh
./guest/deploy.py test
./guest/deploy.py install
./guest/deploy.py verify
./guest/deploy.py rollback
~~~

Run each command separately. The default domain is win10. Use --domain NAME
for a running test guest. Test transfers just the compiler inputs, checks
their SHA-256 hashes, builds and runs TestWire, then tests file replacement
and rollback inside the temporary folder with a simulated task. Install
runs the same compiler and wire tests before updating the real agent.
For a signed build use ./guest/deploy.py install --signing-thumbprint HEX
with a trusted machine code-signing certificate and its private key.
Verify checks the installed release recorded inside Windows. Rebuilding
the Linux viewer is independent and uses the normal CMake commands above.
If the transport disconnects during installation, verify before retrying.

### From Windows

Use an elevated Windows PowerShell session with an interactive user signed in,
the .NET Framework 4 compiler, and an existing enabled VQT-M3-Agent logon task.
Run from a trusted copy of guest/ on the same volume as Program Files and
ProgramData. Test in a disposable Windows VM first with .\build.ps1, which
runs TestWire before building the executable. For a signed deployment, supply
the thumbprint of an existing trusted machine code-signing certificate with
a private key.

~~~powershell
.\deploy.ps1 -Mode Install -SigningThumbprint $thumbprint
.\deploy.ps1 -Mode Verify
.\deploy.ps1 -Mode Rollback
~~~

Omit -SigningThumbprint only for an unsigned local installation. Install builds
and tests the agent, saves a hash-checked backup under Program Files\VirtViewerQt\Clipboard,
replaces the scheduled executable and starts it. A failed startup restores the
previous file. Verify checks the active desktop process path, task state and
installed SHA-256 against agent.json. Rollback swaps the previous release back.
For an end-to-end check, cold start through the installed viewer, verify again
and paste rich text in both directions. Starting the VM directly with virsh
does not supply the Venus renderer socket.
