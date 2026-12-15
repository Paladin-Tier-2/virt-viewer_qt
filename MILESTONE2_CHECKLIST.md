# Milestone 2 implementation and verification checklist

This checklist tracks implementation separately from Gate 2 runtime
acceptance. `[x]` means the implementation builds and its local checks pass;
it does not imply a live VM connection was tested.

## Host implementation and local verification

- [x] QEMU D-Bus display support is available: `qemu-system-x86_64 -display help`
  lists `dbus`.
- [x] Both D-Bus XML profiles validate with `virt-xml-validate`.
- [x] Implemented the libvirt graphics-FD opener and main QEMU D-Bus peer
  connection; the end-to-end connection remains untested.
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

### Local test coverage

- [x] `qemu_protocol` checks graphic-console selection and exact method
  signatures.
- [x] `dbus_peer` checks listener authentication and descriptor ownership.
- [x] `scanout` checks supported formats, layouts, lengths, and update bounds.
- [x] The full host build and all six CTest targets pass.

## Gate 2 runtime acceptance — still open

These checks require launching the viewer against `win10`. They were not run
because the active task explicitly prohibited modifying or operating that VM.

- [ ] Activate the D-Bus profile and start the guest.
- [ ] Confirm the Windows desktop renders and the DMA-BUF scanout path is used
  after boot.
- [ ] Verify tiled and fullscreen resolutions on the internal and external
  displays.
- [ ] Verify Klassy window outline and fullscreen behavior.
- [ ] Verify typing, modifiers, mouse buttons, pointer motion, and wheel input,
  including focus changes without stuck keys.
- [ ] Measure idle CPU and GPU usage with a static desktop.

Do not define, stop, start, restart, or otherwise interact with `win10` until
the restriction is explicitly lifted. The current VM definition and runtime
state were not inspected during this continuation.

## Verification record

On branch `milestone-2-rendering-fixes`, implementation checkpoint `69972dd`
(`Selected the QEMU graphics console`):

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

Targeted `clang-format --dry-run --Werror` checks passed for the new protocol
files and the changed ranges in `qemu_dbus.cpp`. A whole-file check also found
pre-existing formatting differences outside those changed ranges.

`main` remains at the initial snapshot commit `71c270a`. The local Milestone 2
branch contains `3ddad03` (`Hardened scanout and peer setup`) and
`69972dd` (`Selected the QEMU graphics console`). No remote is configured, and
nothing was pushed.

## Files changed on the Milestone 2 branch

- `CMakeLists.txt`; `MILESTONE2_CHECKLIST.md`.
- `host/src/dbus_peer.cpp`, `host/src/dbus_peer.hpp`,
  `host/src/display_widget.cpp`, `host/src/display_widget.hpp`,
  `host/src/qemu_dbus.cpp`, `host/src/qemu_dbus.hpp`,
  `host/src/qemu_protocol.cpp`, `host/src/qemu_protocol.hpp`,
  `host/src/scanout.cpp`, `host/src/scanout.hpp`, `host/src/unique_fd.hpp`.
- `host/tests/test_dbus_peer.cpp`, `host/tests/test_qemu_protocol.cpp`,
  `host/tests/test_scanout.cpp`.

## Next actions when VM operations are authorized

1. Confirm that VM operations are permitted and determine whether the guest can
   be shut down safely.
2. Activate the D-Bus XML profile only after that confirmation; then launch
   `./build/virt-viewer-qt --domain win10`.
3. Record each Gate 2 result above, including the actual resolutions and idle
   CPU/GPU observations. Keep any failed or unavailable check open.
