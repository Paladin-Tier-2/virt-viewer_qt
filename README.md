# virt-viewer-qt

A Qt 6 viewer for a local libvirt domain with a QEMU peer-to-peer D-Bus display.
Opening the viewer starts a shut-off domain or resumes a paused one. Closing
the window leaves the VM running. Another launch for the same URI and domain
requests focus for the existing viewer.

## Build and install

Use a C++20 compiler, CMake 3.20+, Ninja, Qt 6, OpenGL/EGL, GIO (including
gio-unix), Pixman, libdrm headers and pkg-config. The viewer loads
`libvirt.so.0` at runtime. Your user needs permission to open the domain's
graphics console and to start or resume it.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
cmake --install build --prefix "$HOME/.local"
```

Open **Virtual Machine Viewer (Qt)** in Plasma or run
`~/.local/bin/virt-viewer-qt`. In **System Settings → Keyboard → Shortcuts**,
add the application and assign **Meta+O** to its launch action. If the key
already opens another viewer, remove that binding first.

## Settings

The defaults are `win10`, `qemu:///system` and standard mouse input. To use
a guest already configured with QEMU USB Precision Touchpad support, create
`~/.config/virt-viewer-qt/viewer.ini` with these settings.

```ini
[viewer]
domain=win10
uri=qemu:///system
touchpad=native
```

The other input modes are `mouse` and the experimental `relay`. Device settings stay in `touchpad.ini` alongside
`viewer.ini`. Examples are installed in
`~/.local/share/virt-viewer-qt/examples/`.

For a single launch, `--domain`, `--uri`, and one of `--mouse`, `--ptp-native`,
`--ptp-relay` override the saved values. Close
the current viewer before switching input modes. See `--help` for PTP options.


The optional Windows agent in `guest/` provides clipboard synchronization
(text and PNG images) over the existing virtio-serial bridge, independently of
which input mode is selected. Build it on Windows with `guest/build.ps1`.

## QEMU requirements

The viewer works with standard QEMU builds that support the D-Bus display interface.

For native Precision Touchpad input, build QEMU with [qemu-usb-ptp](https://github.com/Paladin-Tier-2/qemu-usb-ptp/tree/32167982282e90376792a38e41960d3e99846d9a) - The project contains the USB device implementation, installation instructions and libvirt configuration tools.

### Optional display refresh patch

QEMU's D-Bus display listener uses a default refresh interval of 30 ms. Reducing this interval to 8 ms allows more frequent display updates.

In `ui/dbus-listener.c`, locate the call to `qemu_console_register_listener()` and add:

```c
qemu_console_listener_set_refresh(&ddl->dcl, 8);
```

Rebuild QEMU after applying the change.

This modification reduces the nominal refresh interval from 30 ms to 8 ms.
