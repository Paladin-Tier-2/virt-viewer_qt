# C++ setup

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
clangd --check=host/src/display_widget.cpp
```

With clangd 23.1.5, the display-widget check can exit nonzero after reporting
`tweak: ExtractFunction` failures while probing refactoring actions.


## Continuous scrolling

Build the viewer as in the README. To collect actual compositor timestamps the
build also needs the matching Qt Gui QPA headers, a C compiler, wayland-client,
wayland-protocols and wayland-scanner. For unpacked Qt headers, point
`-DVQT_QPA_INCLUDE=...` at the versioned QtGui directory containing
`qpa/qplatformnativeinterface.h`. Check for `Wayland presentation feedback enabled`
during configuration. Use `-DVQT_WAYLAND_PRESENTATION=OFF` for the portable path.

Close the existing viewer for the test domain first. The viewer enforces one
instance per URI and domain. The test command uses the same settings, including
the domain and touchpad route, and follows the usual VM startup behavior.

```sh
./scroll-test.sh
VQT_FRAME_PACING=0 ./scroll-test.sh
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
