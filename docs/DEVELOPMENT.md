# Development Guide

## Graphics stack submodules

The accelerated display and input stack is consolidated at the repository root
as independent Git submodules, each pinned to the verified production commit and
preserving its own branches, build directory, and upstream remotes:

| Submodule | Branch | Role |
|---|---|---|
| `qemu/` | `baseline/dbus-refresh-8ms` | Custom QEMU with Venus, DMABUF3, 8 ms D-Bus refresh, high-res wheel, and integrated PTP device |
| `yttrium-virtio-gpu/` | `yttrium-wddm2` | Windows WDDM kernel-mode driver (`viogpu3d.sys`) with refresh-rate support through 240 Hz |
| `virtio-win-mesa/` | `yttrium-experimental` | Windows Direct3D 10/11 user-mode driver (`viogpu_d3d10.dll`); see `virtio-win-mesa/src/gallium/winsys/yttrium/gdi/BUILDING.md` |
| `qemu-usb-ptp/` | `main` | Authoritative source for the native USB Precision Touchpad device, descriptor generator, tests, and libvirt XML helper |

Initialize the top-level submodules after a fresh clone:

```sh
git submodule update --init
```

Develop, build, test, commit, and push inside each submodule independently, then
bump the pinned submodule commit in `virt-viewer_qt`. Keep compiled outputs
inside each submodule's gitignored `build/` directory, and keep VM disks and
headless lab harnesses in the separate `~/Projects/virt-viewer-test` workspace.

### Synchronizing `qemu-usb-ptp` into `qemu/`

`qemu-usb-ptp/` is the **authoritative source** for the native Precision
Touchpad implementation (`src/dev-ptp.c`, `src/ptp-protocol.h`), HID descriptor
generator (`tools/hid_descriptor.py`), installer (`tools/install_qemu_ptp.py`),
libvirt XML helper (`tools/prepare_native_ptp_xml.py`), and unit tests.

`qemu/` carries an integrated copy in
`qemu/hw/usb/{dev-ptp.c,ptp-protocol.h,ptp-descriptor.h}` so the production
QEMU binary includes `-device usb-ptp` out of the box. To prevent maintenance
drift:

1. Never edit `qemu/hw/usb/{dev-ptp.c,ptp-protocol.h,ptp-descriptor.h}` directly.
2. Make and test all PTP device or protocol changes in `qemu-usb-ptp/`:
   ```sh
   python3 -m unittest discover -s qemu-usb-ptp/tools -v
   ```
3. Commit and push `qemu-usb-ptp/`, then resync intentional updates into `qemu/`:
   ```sh
   python3 qemu-usb-ptp/tools/install_qemu_ptp.py --replace qemu
   ```
4. Commit the synced update in `qemu/` and bump both submodule pointers in
   `virt-viewer_qt`.

## Source layout

Host C++ sources under `host/src/` are organized by subsystem (keeping
`main.cpp` and `unique_fd.hpp` at the `host/src/` root and `host/tests/` flat):

- `host/src/app/` — application lifecycle, launch options, viewer sessions, single-instance lock, and main window
- `host/src/display/` — display widget, OpenGL/EGL rendering, DMA-BUF pool/snapshots, scanout, frame clock/fences/presenter, and presentation feedback
- `host/src/input/` — keyboard mapping, mouse wheel handling, gesture routing, and native PTP input/protocol
- `host/src/vm/` — QEMU D-Bus client, protocol helpers, libvirt FD lookup, and Venus renderer initialization
- `host/src/clipboard/` — bridge client and clipboard wire protocol

## C++ setup

The project uses clangd for C++ diagnostics. Generate the compilation database
from the repository root with the existing Ninja build directory:

```sh
cmake -S . -B build -G Ninja -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
```

The root `.clangd` file points clangd to `build/compile_commands.json`. The
database contains generated build data and is covered by `.gitignore`; do not
commit it.

Check Qt-dependent translation units with:

```sh
clangd --check=host/src/main.cpp
clangd --check=host/src/display/display_widget.cpp
```

With clangd 23.1.5, the display-widget check can exit nonzero after reporting
`tweak: ExtractFunction` failures while probing refactoring actions.

## Continuous scrolling

Build the viewer as in [README.md](../README.md). To collect actual compositor
timestamps the build also needs the matching Qt Gui QPA headers, a C compiler,
wayland-client, wayland-protocols and wayland-scanner. For unpacked Qt headers,
point `-DVQT_QPA_INCLUDE=...` at the versioned QtGui directory containing
`qpa/qplatformnativeinterface.h`. Check for `Wayland presentation feedback enabled`
during configuration. Use `-DVQT_WAYLAND_PRESENTATION=OFF` for the portable path.

Close the existing viewer for the test domain first. The viewer enforces one
instance per URI and domain. The test command uses the same settings, including
the domain and touchpad route, and follows the usual VM startup behavior.

```sh
./tools/scroll-test.sh
VQT_FRAME_PACING=0 ./tools/scroll-test.sh
```

Keep the window on the same display at the same size, scroll through the same
content, then close the viewer after each pass. The second command requests
immediate painting with the same damage and synchronization code. The wrapper
prints a report and leaves a private log under `build/`. Logs contain event times,
scroll deltas, virtual contact coordinates, and frame IDs. Only lines prefixed
with `vqt-frame` enter the log. Python 3.10 or later can compare saved runs with
`python3 tools/scroll_trace.py build/scroll-*.log`. Running the binary directly
leaves tracing off unless `VQT_FRAME_TRACE=1` is set.

### Reading a trace

The report groups at least three nonzero wheel deltas with no delivery gap
over 150 ms. Longer pauses split runs. This focuses on continuous movement
and can exclude long freezes. Record one display and workload per trace.

* Compare source timestamp gaps with Qt delivery, moving PTP contacts and socket
  writes. Writes include keepalives. They establish host delivery to the socket,
  without confirming when Windows processed the USB reports.
* Arrival is the first QEMU damage notification dispatched in a batch.
  Capture begins after gathering damage. Captured marks GPU submission, and
  reply marks completion of the shared-buffer read before acknowledging QEMU.
  A fallback synchronous read completes inside capture.
* The viewer accumulates changes in an owned GPU texture. After repeated pairs
  of closely spaced partial captures, the first part can wait up to one Qt
  timer millisecond for a companion. A new capture or compositor callback can
  release the paint early. GUI stalls can delay timer dispatch. Superseded
  snapshots still contribute pixels. The producer never waits for a screen
  refresh. Missing or stale timing feedback disables the timer.
* Qt swap and Wayland presentation are separate stages. For the most uneven
  gaps, source, swap and present follow the same pair of visible frame IDs.
  Change is presentation spacing minus source spacing. Positive values mean
  the two updates spread apart, negative values mean they moved closer.
  Compare adjacent gaps and missed refreshes, especially long gaps followed
  by short ones. No individual input event is attributed to a guest frame.
  Compositor timestamps cannot establish pixel movement or panel response.

### GPU probe without a VM

With GBM development headers, build the optional probe. Select the render node
that corresponds to the viewer GPU. The example uses an 8 ms producer timer.

```sh
cmake --build build --target scroll_probe
VQT_FRAME_TRACE=1 VQT_PROBE_BURST=1 build/scroll_probe /dev/dri/renderD128 8 2>build/probe.log
python3 tools/scroll_trace.py build/probe.log
```

The probe posts synthetic touchpad events to a private socket sink and samples
a static 2560 × 1440 DMA-BUF through the viewer widget. The two streams are
independent. Burst mode sends two half-frame updates separated by a GPU fence.
Omit `VQT_PROBE_BURST` for full-frame updates. The probe bypasses the QEMU
D-Bus producer and Windows. Its presentation gaps describe the host pipeline.

See [accelerated-display.md](accelerated-display.md) for the display pipeline
architecture, environment flags, and recorded presentation measurements, and
[../tools/wheel/README.md](../tools/wheel/README.md) for the diskless wheel
harness.
