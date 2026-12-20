
# virt-viewer-qt

A native Qt 6 viewer for QEMU/KVM virtual machines using the D-Bus display interface, with DMA-BUF rendering, native Precision Touchpad support, and bidirectional clipboard synchronization.



<p align="center">
  <img width="800" alt="virt-viewer-qt"
       src="https://github.com/user-attachments/assets/3aec06b9-9e06-42fe-bb62-2d7b98051593" />
</p>

## Build and install

```sh
git clone --recurse-submodules https://github.com/Paladin-Tier-2/virt-viewer_qt.git
cd virt-viewer_qt
```

Use a C++20 compiler, CMake 3.20+, Ninja, Qt 6, OpenGL/EGL, GIO (including
gio-unix), Pixman, libdrm headers and pkg-config. The viewer loads
`libvirt.so.0` at runtime, your user needs permission to open the domain's
graphics console and to start or resume it.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
cmake --install build --prefix "$HOME/.local"
```

The installed desktop entry launches the viewer directly. When a local
domain requests `x-venus-server-fdset`, the viewer starts it paused, hands
the render server socket to QEMU and resumes it. Use the viewer for cold
boots so the socket is ready before the guest initializes its GPU.
This path requires GLib 2.68+, libvirt-qemu with FD passing, util-linux
`setpriv` and `/usr/libexec/virgl_render_server`. The renderer uses the
system Vulkan manifest selected by the domain's `VK_DRIVER_FILES`.
Connections to running guests reuse the existing renderer.

## VM configuration

The viewer connects to an existing libvirt domain. Shut down the VM before
changing its configuration, and back up the original XML.

```sh
virsh -c qemu:///system dumpxml win10 > win10-backup.xml
virsh -c qemu:///system edit win10
```

Replace `win10` with your domain name. Under `<devices>`, replace the existing
SPICE or VNC graphics element with:

```xml
<graphics type='dbus' p2p='yes'/>
```

For DMA-BUF rendering, use a video device and QEMU backend that support
DMA-BUF scanout. Enable OpenGL on the D-Bus display if your configuration supports it:

```xml
<graphics type='dbus' p2p='yes'>
  <gl enable='yes'/>
</graphics>
```

Open **Virtual Machine Viewer (Qt)** in Plasma or run
`~/.local/bin/virt-viewer-qt --domain win10`.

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

The supported input modes are `mouse` and `native`. Device settings stay in
`touchpad.ini` alongside
`viewer.ini`. Examples are installed in
`~/.local/share/virt-viewer-qt/examples/`.

For a single launch, `--domain`, `--uri`, and either `--mouse` or `--ptp-native`
override the saved values. Close the current viewer before switching input modes.
See `--help` for PTP options.

Mouse wheel sensitivity can be set independently in `viewer.ini`:

```ini
[mouse]
scroll_gain=1.0
```

Values between 0.1 and 10 are supported. A gain of 0.5 forwards one wheel
step for every two detents; 2.0 forwards two steps per detent. This applies
to physical mouse wheel events, including horizontal and Ctrl+wheel events,
without changing the touchpad settings. Use `--mouse-scroll-gain` to override
it for a single launch. Close the viewer before changing the setting.


## Clipboard synchronization

The optional Windows agent in `guest/` provides clipboard synchronization
(text and PNG images) over the existing virtio-serial bridge, independently of
which input mode is selected. Build it on Windows with `guest/build.ps1`.

Add the following channel under `<devices>` in the libvirt domain XML:

```xml
<channel type='tcp'>
  <source mode='bind' host='127.0.0.1' service='47291'/>
  <protocol type='raw'/>
  <target type='virtio' name='org.local.touchpad.0'/>
</channel>
```

The VM needs a virtio-serial controller and the Windows VirtIO serial driver.
Copy the `guest/` directory to Windows, open PowerShell in that directory and run:

```powershell
.\build.ps1
& "$env:TEMP\virt-viewer-qt-guest\win10-bridge-agent.exe"
```

Run the agent in the logged-in Windows desktop session. If the serial device
cannot be opened due to permissions, run it with elevated privileges. For
automatic startup, configure a scheduled task to run the agent at user logon.
Copy the executable to a permanent location before creating the task.

## Graphics stack submodules

The full accelerated display and input stack is consolidated at the repository
root as independent Git submodules, each pinned to the verified production
commit and preserving its own branches, build directory, and upstream remotes:

| Submodule | Branch | Role |
|---|---|---|
| `qemu/` | `baseline/dbus-refresh-8ms` | Custom QEMU with Venus, DMABUF3, 8 ms D-Bus refresh, high-res wheel, and integrated PTP device |
| `yttrium-virtio-gpu/` | `yttrium-wddm2` | Windows WDDM kernel-mode driver (`viogpu3d.sys`) with refresh-rate support through 240 Hz |
| `virtio-win-mesa/` | `yttrium-experimental` | Windows Direct3D 10/11 user-mode driver (`viogpu_d3d10.dll`); see `virtio-win-mesa/src/gallium/winsys/yttrium/gdi/BUILDING.md` |
| `qemu-usb-ptp/` | `main` | Authoritative source for the native USB Precision Touchpad device, descriptor generator, tests, and libvirt XML helper |

If you cloned without `--recurse-submodules`, initialize the top-level
submodules with:

```sh
git submodule update --init
```

Each submodule remains independently buildable and pushable to its own fork or
upstream remote. Keep VM disks and headless test harnesses in the separate
`virt-viewer-test` workspace outside this repository.

### `qemu-usb-ptp` and QEMU PTP synchronization

`qemu-usb-ptp/` is the **authoritative source** for the native Precision
Touchpad implementation (`src/dev-ptp.c`, `src/ptp-protocol.h`), HID descriptor
generator (`tools/hid_descriptor.py`), installer (`tools/install_qemu_ptp.py`),
libvirt helper (`tools/prepare_native_ptp_xml.py`), and unit tests.

`qemu/` carries an integrated copy in
`qemu/hw/usb/{dev-ptp.c,ptp-protocol.h,ptp-descriptor.h}` so the production
QEMU build includes `-device usb-ptp` out of the box. To prevent maintenance
drift:

1. Never edit `qemu/hw/usb/{dev-ptp.c,ptp-protocol.h,ptp-descriptor.h}` directly.
2. Make and test all PTP device or protocol changes in `qemu-usb-ptp/`:
   ```sh
   python3 -m unittest discover -s qemu-usb-ptp/tools -v
   ```
3. Commit and push `qemu-usb-ptp/`, then sync the updated files into `qemu/`:
   ```sh
   python3 qemu-usb-ptp/tools/install_qemu_ptp.py qemu
   ```
4. Commit the synced update in `qemu/` and bump both submodule pointers in
   `virt-viewer_qt`.

## QEMU requirements

The viewer works with standard QEMU builds that support the D-Bus display
interface. For the full accelerated stack (Venus, DMABUF3, 8 ms D-Bus refresh,
and native Precision Touchpad), build from the `qemu/` submodule or follow
`qemu-usb-ptp/README.md` when patching another QEMU tree.

Use the path to your compiled QEMU binary when running
`qemu-usb-ptp/tools/prepare_native_ptp_xml.py --emulator`. Once the VM is
configured, launch the viewer with `--ptp-native` or set `touchpad=native` in
`viewer.ini` as shown above. Native touchpad input uses the built-in Windows
Precision Touchpad driver and does not require the clipboard agent.

### Optional display refresh patch

QEMU's D-Bus display listener uses a default refresh interval of 30 ms. Reducing this interval to 8 ms allows more frequent display updates.

In `ui/dbus-listener.c`, locate the call to `qemu_console_register_listener()` and add:

```c
qemu_console_listener_set_refresh(&ddl->dcl, 8);
```

Rebuild QEMU after applying the change.

This modification reduces the nominal refresh interval from 30 ms to 8 ms.
