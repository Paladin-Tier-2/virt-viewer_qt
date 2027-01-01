# Setup

## Contents

- [Requirements](#requirements)
- [Configure the domain](#configure-the-domain)
- [Launch](#launch)
- [Settings and CLI overrides](#settings-and-cli-overrides)
- [Native Precision Touchpad](#native-precision-touchpad)
- [Windows clipboard sync](#windows-clipboard-sync)
  - [Start at logon](#start-at-logon)
  - [Update the Windows clipboard agent](DEVELOPMENT.md#updating-the-windows-clipboard-agent)
- [Dynamic resolution](#dynamic-resolution)

For hardware-accelerated Windows graphics, custom QEMU flags, Venus cold-boot setup, Yttrium driver installation, and 240 Hz configuration, see [Accelerated Windows display](accelerated-display.md#setup).

## Requirements

Building requires these tools and libraries:

- C++20 compiler
- CMake 3.20+
- Ninja
- Qt 6
- OpenGL and EGL
- GIO (including `gio-unix`)
- Pixman
- libdrm headers
- `pkg-config`

At runtime, the viewer loads `libvirt.so.0`. Your user needs permission to open the domain graphics console and to start or resume the domain.

On Ubuntu 24.04 (unaccelerated stock QEMU):

```sh
sudo apt install cmake ninja-build pkg-config g++ qt6-base-dev qt6-base-private-dev \
  qt6-wayland libgl1-mesa-dev libegl1-mesa-dev libopengl-dev libglib2.0-dev \
  libpixman-1-dev libdrm-dev libgbm-dev libwayland-dev wayland-protocols \
  libvirt-daemon-system qemu-system-modules-opengl
```

See [README.md](../README.md#build-and-install) for build and install commands.

## Configure the domain

Shut down the domain first, then back up and edit its XML. Set `DOMAIN` to your libvirt domain name (the default is `win10`).

1. Save a backup and open the domain XML:

   ```sh
   DOMAIN=win10
   virsh -c qemu:///system dumpxml "$DOMAIN" > "$DOMAIN-backup.xml"
   virsh -c qemu:///system edit "$DOMAIN"
   ```

2. Under `<devices>`, replace the existing SPICE or VNC `<graphics>` element with:

   ```xml
   <graphics type='dbus' p2p='yes'/>
   ```

3. If your QEMU backend and video device support DMA-BUF scanout, enable OpenGL on D-Bus:

   ```xml
   <graphics type='dbus' p2p='yes'>
     <gl enable='yes'/>
   </graphics>
   ```

For VirtIO GPU with Venus and 240 Hz support, follow [accelerated-display.md](accelerated-display.md#setup).

## Launch

Open **Virtual Machine Viewer (Qt)** in Plasma, or run:

```sh
DOMAIN=win10
~/.local/bin/virt-viewer-qt --domain "$DOMAIN"
```

## Settings and CLI overrides

Close the viewer before you edit `viewer.ini` or switch input modes.

The viewer reads `~/.config/virt-viewer-qt/viewer.ini`. Defaults are domain `win10`, URI `qemu:///system`, and `mouse` input. Example files are installed in `~/.local/share/virt-viewer-qt/examples/`.

To use native USB Precision Touchpad input by default:

```ini
[viewer]
domain=win10
uri=qemu:///system
touchpad=native
```

Valid `touchpad` values are `mouse` and `native`. Put touchpad device settings in `touchpad.ini` next to `viewer.ini`.

Set mouse wheel sensitivity in `viewer.ini`:

```ini
[mouse]
scroll_gain=1.0
```

Use a value from `0.1` to `10`. A value of `0.5` sends one wheel step per two detents, and `2.0` sends two steps per detent. This applies to physical mouse wheels, including horizontal scroll and Ctrl+wheel. It does not change touchpad settings.

Clipboard sync defaults to QEMU's private D-Bus chardev (`org.local.touchpad.0`) and stays off when the domain has no matching `<channel type='dbus'>`. To use the legacy localhost TCP channel (`127.0.0.1:47291`) or disable clipboard sync explicitly:

```ini
[clipboard]
; dbus (default), tcp, or off
mode=dbus
channel=org.local.touchpad.0
```

CLI flags override saved settings for one launch:

| Flag | Effect |
| --- | --- |
| `--domain <name>` | Override the domain name |
| `--uri <uri>` | Override the libvirt URI |
| `--mouse` | Use standard mouse input |
| `--ptp-native` | Use native USB Precision Touchpad input |
| `--mouse-scroll-gain <value>` | Override wheel sensitivity (`0.1` to `10`) |
| `--clipboard <mode>` | Override clipboard transport (`dbus`, `tcp`, or `off`) |
| `--no-clipboard` | Disable clipboard sync for this launch |
| `--help` | List all options, including PTP flags |

## Native Precision Touchpad

Native touchpad input uses the built-in Windows Precision Touchpad driver. Note that QEMU marks `usb-ptp` unmigratable, so live migration, managed save/restore, and memory snapshots are blocked while it is attached.

[Build QEMU](accelerated-display.md#1-build-qemu) from the `qemu/` submodule (see [DEVELOPMENT.md](DEVELOPMENT.md#submodules)). Patching a different QEMU tree with [qemu-usb-ptp/README.md](https://github.com/Paladin-Tier-2/qemu-usb-ptp/blob/main/README.md) adds `usb-ptp` touchpad support only.

For raw `/dev/input/event*` touchpad access without joining the `input` group (which would let any process running as your user read keyboard input), grant active-session ACL access to touchpads only. Place the rule before `73-seat-late.rules`:

```sh
sudo tee /etc/udev/rules.d/70-virt-viewer-qt-touchpad.rules <<'EOF'
SUBSYSTEM=="input", KERNEL=="event*", ENV{ID_INPUT_TOUCHPAD}=="1", TAG+="uaccess"
EOF
sudo udevadm control --reload-rules
sudo udevadm trigger --subsystem-match=input
```

Shut down the domain before you apply the generated XML.

1. Dump the domain XML and generate a candidate XML with your compiled QEMU binary:

   ```sh
   DOMAIN=win10
   QEMU_BIN=/opt/qemu-vqt/bin/qemu-system-x86_64
   SOURCE_XML="$DOMAIN-pre-ptp.xml"
   OUTPUT_XML="$DOMAIN-ptp.xml"

   virsh -c qemu:///system dumpxml "$DOMAIN" > "$SOURCE_XML"
   python3 qemu-usb-ptp/tools/prepare_native_ptp_xml.py --emulator "$QEMU_BIN" "$SOURCE_XML" "$OUTPUT_XML"
   ```

2. Review the diff and define the updated XML:

   ```sh
   diff -u "$SOURCE_XML" "$OUTPUT_XML" || true
   virsh -c qemu:///system define "$OUTPUT_XML"
   ```

3. Launch with `--ptp-native`, or set `touchpad=native` in `viewer.ini`.

## Windows clipboard sync

The viewer and the optional Windows agent in `guest/` negotiate plain text, HTML and PNG images over virtio-serial. Clipboard sync works independently of the input devices.

Before you start, confirm that the domain has a virtio-serial controller and the guest has the Windows VirtIO serial driver. By default, `virt-viewer-qt` attaches to QEMU's private D-Bus chardev and passes a Unix socketpair once at startup. No local TCP port is opened.

1. Shut down the domain and [back up its XML](#configure-the-domain). Add this channel under `<devices>`.

   ```xml
   <channel type='dbus'>
     <source channel='org.local.touchpad.0'/>
     <target type='virtio' name='org.local.touchpad.0'/>
   </channel>
   ```

   `org.local.touchpad.0` is the virtio-serial device name opened by `guest/GuestAgent.cs`.

   If your domain still uses the legacy localhost TCP channel (`127.0.0.1:47291`), enable it explicitly with `mode=tcp` under `[clipboard]` in `viewer.ini` or `--clipboard tcp`. Prefer `type='dbus'`, because localhost TCP lets any local process connect to port `47291` and read or overwrite your clipboard.

2. [Start the VM](#launch), sign in to Windows and copy `guest/` to the guest. Open Windows PowerShell in that directory to build and run the agent in your desktop session.

   ```powershell
   .\build.ps1
   & "$env:TEMP\virt-viewer-qt-guest\win10-bridge-agent.exe"
   ```

3. Copy and paste plain text, formatted HTML and a PNG image in both directions. If Windows denies access to the serial device, run the agent as administrator.

### Start at logon

1. Copy `%TEMP%\virt-viewer-qt-guest\win10-bridge-agent.exe` to `%ProgramData%\VirtViewerQt\Clipboard\bin\win10-bridge-agent.exe`. Create the directories if needed and keep the installed executable on the same volume as `%ProgramFiles%`.
2. In Task Scheduler, create an enabled task named `VQT-M3-Agent` in the root Task Scheduler Library. Select your Windows desktop account, **Run only when user is logged on**, and an enabled **At log on** trigger for that account.
3. Add a single **Start a program** action with the full, expanded path to the executable. Select **Run with highest privileges** if the serial device requires administrator access.
4. Close the manually launched agent and remove any old Startup-folder shortcut for it. Run the task and test clipboard sync in both directions.

The deployment script checks the task in the root Task Scheduler Library and the executable path in its action. For subsequent updates, see [Updating the Windows clipboard agent](DEVELOPMENT.md#updating-the-windows-clipboard-agent).

## Dynamic resolution

Dynamic resolution comes from Vadim Rozenfeld's user-mode helper `viogpuap.exe` ([virtio-win/kvm-guest-drivers-windows](https://github.com/virtio-win/kvm-guest-drivers-windows), `yttrium-virtio-gpu/viogpu/viogpuap/viogpuap.cpp`), which Åke Rehnman packaged alongside the Yttrium driver with automatic `vgpusrv` service installation ([`1d67e5f8`](https://github.com/Paladin-Tier-2/yttrium-virtio-gpu/commit/1d67e5f86c684464e7954d6682da06a0fbaf6ce9)).

`viogpuap.exe` listens for resolution-change events from the Windows VirtIO-GPU driver and applies the requested resolution through `SetDisplayConfig()`.

If you want that feature without the Yttrium driver package, you can put `viogpuap.exe` in the Windows Startup folder.

