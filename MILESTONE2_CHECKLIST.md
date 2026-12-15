# Milestone 2 implementation and verification checklist

This checklist tracks host implementation separately from Gate 2 runtime
acceptance. `[x]` marks work verified by the stated checks; it does not imply
that the full Gate 2 suite has passed.

## Host implementation and local verification

- [x] QEMU D-Bus display support is available: `qemu-system-x86_64 -display help`
  lists `dbus`.
- [x] Both D-Bus XML profiles validate with `virt-xml-validate`.
- [x] Implemented the libvirt graphics-FD opener and main QEMU D-Bus peer
  connection. The viewer now creates the Unix socketpair locally and passes
  the QEMU end to `virDomainOpenGraphics`, so QEMU authenticates the viewer's
  peer credentials.
- [x] Selected the first console whose `Type` is `Graphic` and rejected a
  missing graphic console.
- [x] Checked introspection for the complete `RegisterListener(h)` and
  `SetUIInfo(qqiiuu)` signatures, including empty output signatures.
- [x] Implemented the authenticated listener peer, listener object export, and
  delayed message processing until registration completes.
- [x] Validated DMA-BUF and software scanout formats, dimensions, stride,
  buffer length, and update-region bounds before use.
- [x] Added move-only DMA-BUF descriptor ownership and EGL/GL resource cleanup.
- [x] Implemented software scanout, DMA-BUF display, cursor handling, dynamic
  resize, keyboard, pointer, and wheel paths.
- [x] Handle `UpdateDMABUF` on the GUI thread, synchronously render into the
  `QOpenGLWidget` framebuffer, and call `glFinish()` before replying to QEMU.
  This is demand-driven; no continuous render timer is used.
- [x] Map texture V coordinates according to QEMU's `y0_top` convention. This
  matches the vertical flip used by QEMU's GTK EGL renderer.
- [x] Display and log DMA-BUF import failures, including EGL/GL diagnostics,
  and log successful imports and the first completed DMA-BUF frame.

### QEMU 11.1.3 synchronization and fallback findings

- QEMU flushes guest GL work and waits for the `UpdateDMABUF` method reply
  before resuming rendering. The viewer must finish sampling the shared
  framebuffer before it replies.
- The D-Bus v1 update call does not transfer GTK's native-fence FD. The viewer
  performs its render on the GUI thread and waits for completion with
  `glFinish()` before acknowledging the update.
- QEMU's D-Bus v1 DMA-BUF scanout path does not automatically switch to
  software scanout when the viewer cannot import the buffer. Import failures
  therefore remain visible in the viewer instead of being described as a
  QEMU fallback.

### Local test coverage

- [x] `qemu_protocol` checks graphic-console selection and exact method
  signatures.
- [x] `dbus_peer` checks listener authentication and descriptor ownership.
- [x] `scanout` checks supported formats, layouts, lengths, and update bounds.
- [x] The full host build and all six CTest targets pass.

## Gate 2 runtime acceptance — still open

The limited visual check is permitted only while `win10` is already running
with its existing D-Bus profile. Do not redefine, stop, start, or restart the
VM.

- [x] Read-only inspection confirmed `win10` is running and both active and
  inactive XML use D-Bus graphics with GL enabled and VirtIO 3D video.
- [x] The viewer acquired the libvirt graphics FD, authenticated to QEMU's
  display D-Bus connection, and registered its listener.
- [x] The first visual attempt received a DMA-BUF update, but
  `QOpenGLWidget::repaint()` did not synchronously execute `paintGL()`. The
  viewer showed an error overlay; the update was not acknowledged as consumed.
- [x] The revised direct `paintGL()` path displayed the Windows desktop. The
  visual check exposed an upside-down image; the texture mapping now follows
  QEMU's `y0_top` behavior.
- [x] Confirmed the corrected orientation in live captures from both the
  Milestone 2 and renderer-refactor viewers; the Windows Settings screen is
  upright. KWin's per-window capture worked after the regular screenshot tools
  were blocked by the compositor.
- [x] Confirmed the live scanout path from listener and widget summaries:
  `Scanout=0`, `Update=0`, `ScanoutDMABUF=12`, `UpdateDMABUF=606`, with 12
  successful EGL imports, no failures, 1,232 DMA-BUF paints, and no software
  frames. QEMU supplied XB24 and AB24 buffers with the invalid/no-modifier
  sentinel. The first update rectangle was `(0, 604, 103, 111)`.
- [x] Verified resize on the internal 1.25x display: initial/tiled `1245x1353`,
  maximized `2560x1398`, and fullscreen `2560x1440`; restore and repeated
  maximize/restore returned to the initial size without visible corruption.
  These earlier resize checks used KWin's window API.
- [x] Verified the viewer's `F11` entry/exit and `Ctrl+Alt+F` fallback while
  KWin identified the viewer as active. KWin reported `fullscreen=true` on
  entry and `fullscreen=false` after each exit.
- [x] Verified guest keyboard input: `Ctrl+Esc` opened Start, and typing
  `notepad` displayed the expected Windows search result without launching it.
- [ ] Verify the Klassy outline.
- [ ] Verify mouse buttons, pointer motion, wheel input, and focus-loss key
  release. Synthetic pointer events could not be reliably targeted to the
  viewer, so those attempts are not counted as guest input tests.
- [ ] Verify DP-2/HDMI-A-1 resolution behavior. This is blocked because
  `kscreen-doctor -o` currently lists only the connected `eDP-1` output.
- [x] Confirmed one guest pointer-visibility callback and an upright Windows
  desktop in a capture of the active MVP viewer window.
- [x] Completed repeated internal-display resize/fullscreen cycles without a
  viewer crash; `win10` remained running and its XML was not changed.
- [x] Sampled the renderer-refactor viewer with a static desktop: process CPU
  was 0.00% over 10 seconds and RSS was 197,596 KiB.
- [x] Attributed viewer idle GPU use with per-process AMDGPU DRM counters.
  Across a 10.001-second static sample, `drm-engine-gfx` and
  `drm-engine-compute` each changed by 0 ns (0.0%); CPU ticks also did not
  change. At the sampled `2519x1353` viewer size, RSS was 224,628 KiB, VRAM
  residency was 118,812 KiB, and GTT residency was 24,664 KiB.

The instrumented MVP viewer also measured 0.00% process CPU over a 10-second
static sample, with 197,588 KiB RSS, 46,988 KiB anonymous RSS, and 54,460 KiB
private memory. The system-wide AMD GPU busy counter changed from 0% to 68%
during that sample and could not be attributed to the viewer. Later
per-process DRM counters provide the idle attribution recorded above.

A separate low-activity live timing sample included repeated window resizes.
Across the 42.68-second interval between DMA-BUF updates, 25 `UpdateDMABUF`
calls arrived (0.562 Hz average); all 25 were synchronously rendered before
acknowledgement. Interval buckets were 0 below 4.17 ms, 3 from 4.17–8.33 ms,
6 from 8.33–16.67 ms, and 15 at or above 16.67 ms. Mean `paintGL` process CPU
time was 0.0315 ms and mean `glFinish()` wait was 0.607 ms. The viewer painted
62 DMA-BUF frames total in that run, including Qt-scheduled repaints. This is
not a representative animation workload, and the 240 Hz target has not been
demonstrated.

The full acceptance suite is intentionally outside this lightweight visual
check.

## Verification record

The libvirt authentication fix and DMA-BUF rendering/orientation changes are
committed on `milestone-2-rendering-fixes` and pushed to the private
`origin/milestone-2-rendering-fixes` branch. The documentation checkpoint
recording that push is committed separately. `main` remains unchanged at
`71c270a`.

```text
cmake --build build
ctest --test-dir build --output-on-failure
```

Result: build succeeded and **6/6 tests passed** (`wire`, `gesture`, `keymap`,
`scanout`, `dbus_peer`, `qemu_protocol`).

Also passed:

```text
qemu-system-x86_64 -display help | grep -w dbus
virt-xml-validate xml/win10-dbus-private.xml
virt-xml-validate xml/win10-dbus-virtiofs.xml
./build/virt-viewer-qt --help
git diff --check
```

Targeted `clang-format --dry-run --Werror` checks passed for the changed ranges
in `display_widget.cpp`, `libvirt_fd.cpp`, and `main.cpp`. A whole-file check
also found pre-existing formatting differences outside those changed ranges.

The GitHub repository is private:
`https://github.com/Paladin-Tier-2/virt-viewer_qt`. The feature branch tracks
`origin/milestone-2-rendering-fixes` and was verified pushed; no PR was opened.
`main` and `origin/main` remain at `71c270a` (`Captured the initial state`).

## Files changed on the Milestone 2 branch

- `CMakeLists.txt`; `MILESTONE2_CHECKLIST.md`.
- `host/src/dbus_peer.cpp`, `host/src/dbus_peer.hpp`,
  `host/src/display_widget.cpp`, `host/src/display_widget.hpp`,
  `host/src/libvirt_fd.cpp`, `host/src/main.cpp`,
  `host/src/qemu_dbus.cpp`, `host/src/qemu_dbus.hpp`,
  `host/src/qemu_protocol.cpp`, `host/src/qemu_protocol.hpp`,
  `host/src/scanout.cpp`, `host/src/scanout.hpp`, `host/src/unique_fd.hpp`.
- `host/tests/test_dbus_peer.cpp`, `host/tests/test_qemu_protocol.cpp`,
  `host/tests/test_scanout.cpp`.

## Next actions

1. Verify mouse movement/buttons/wheel and focus-loss key release using a
   method that demonstrably targets the viewer; current unattended pointer
   injection can focus the host terminal instead.
2. Verify the Klassy outline and external-display sizing when an external
   display is connected. Only `eDP-1` is currently available.
3. If measuring the 240 Hz target, use a representative animated guest workload;
   the static/resize timing sample is not suitable for that claim.
