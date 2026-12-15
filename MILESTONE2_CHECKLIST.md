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
- [ ] Confirm successful DMA-BUF import and first-frame logs. Both viewers
  displayed the Windows desktop without an error overlay, but neither emitted
  the DMA-BUF import or first-frame log, so the zero-copy path remains
  unverified.
- [ ] Verify tiled and fullscreen resolutions on the internal and external
  displays.
- [ ] Verify Klassy window outline and fullscreen behavior.
- [ ] Verify typing, modifiers, mouse buttons, pointer motion, and wheel input,
  including focus changes without stuck keys.
- [x] Sampled the renderer-refactor viewer with a static desktop: process CPU
  was 0.00% over 10 seconds and RSS was 197,596 KiB.
- [ ] Attribute idle GPU use to the viewer. The system-wide AMD GPU counter
  ranged from 0–30% with the viewer open and 0–4% without it; compositor and
  browser activity make this counter too noisy to attribute per process.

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

1. Verify the running viewer's DMA-BUF import and first-frame logs without
   changing `win10`; visually confirm the corrected orientation if the current
   Wayland compositor allows a screenshot.
2. Keep the remaining Gate 2 acceptance checks open until separately tested.
