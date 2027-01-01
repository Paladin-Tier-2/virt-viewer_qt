# Accelerated Windows display

This guide covers how you can get a paravirtualized GPU, what each piece of the stack does, and which options control the display path.

## Contents

- [Pipeline overview](#pipeline-overview)
- [Setup](#setup)
  - [Build QEMU](#1-build-qemu)
  - [Identify the host GPU](#2-identify-the-host-gpu)
  - [Configure the VM](#3-configure-the-vm)
  - [Install Yttrium](#4-install-yttrium)
  - [Configure refresh rate](#5-configure-refresh-rate)
- [Update an existing QEMU installation](#update-an-existing-qemu-installation)
- [Display options](#display-options)
- [Implementation notes](#implementation-notes)
- [Limitations](#limitations)
- [Rebuilding and updating the Mesa driver](#rebuilding-and-updating-the-mesa-driver)
  - [Deployment prerequisites](#deployment-prerequisites)
  - [Configure the target and signing guest](#configure-the-target-and-signing-guest)
  - [Update an existing Windows guest](#updating-an-existing-windows-guest)
  - [Verify the installed driver](#verify-the-installed-driver)
  - [Driver development](#driver-development)
  - [Recover an interrupted upgrade](#recover-an-interrupted-upgrade)
  - [Roll back the Windows driver](#roll-back-the-windows-driver)

## Pipeline overview

![Accelerated Windows display pipeline](diagrams/accelerated-display-pipeline.svg)

Direct3D 10/11 calls go from Mesa's user-mode driver and Venus through Yttrium's WDDM kernel driver to QEMU. On the host, `virgl_render_server` runs them on the Vulkan GPU, and QEMU sends the scanout back to `virt-viewer-qt` as a DMA-BUF over D-Bus. *(Source: [diagrams/accelerated-display-pipeline.excalidraw](diagrams/accelerated-display-pipeline.excalidraw))*

## Setup

Validated on Linux/Wayland (KDE Plasma / KWin) hosts with AMD RADV (Radeon 680M) and Windows 10 x64 guests up to 2560×1440 at 240 Hz, including 125% fractional host scaling.

### Prerequisites

- **Build**: initialized submodules ([DEVELOPMENT.md](DEVELOPMENT.md#submodules)), GLib 2.64+ (`gdbus-codegen` for `-display dbus`), and `virglrenderer` 1.x (SPICE is not needed).
- **Venus runtime**: GLib 2.68+, `libvirt-qemu` with FD passing (`virDomainQemuMonitorCommandWithFiles`), `util-linux` `setpriv` (`/usr/bin/setpriv`), and `/usr/libexec/virgl_render_server` (from the `virgl-server` package on Debian/Ubuntu). On AppArmor-enabled distros such as Ubuntu, installing QEMU under `/opt` may also require an AppArmor override for libvirt.

### 1. Build QEMU

For an existing user-owned installation, see [Update an existing QEMU installation](#update-an-existing-qemu-installation).

For a first installation, run these commands from the viewer repository root. Adjust `--prefix` if you want a different install path. Put the resulting `<prefix>/bin/qemu-system-x86_64` in your domain's `<emulator>` element.

```sh
mkdir -p qemu/build
cd qemu/build
../configure --prefix=/opt/qemu-vqt --target-list=x86_64-softmmu \
  --enable-kvm --enable-dbus-display --enable-opengl \
  --enable-virglrenderer --disable-spice --disable-spice-protocol
make -j"$(nproc)"
sudo make install
```

### 2. Identify the host GPU

List available GPUs and their stable PCI render-node symlinks. Prefer `/dev/dri/by-path/pci-*-render` over `/dev/dri/renderD128`, because `renderD*` numbers can change across boots on multi-GPU hosts.

```sh
lspci -nn | grep -E "VGA|3D|Display"
ls -l /dev/dri/by-path/*-render
```

List Vulkan drivers and system ICD manifests:

```sh
vulkaninfo --summary | grep -E "GPU[0-9]|deviceName|driverName|driverInfo"
ls -l /usr/share/vulkan/icd.d/*.json
```

If you set `VK_DRIVER_FILES`, `virt-viewer-qt` accepts only a single, regular (non-symlink), root-owned `.json` file directly under `/usr/share/vulkan/icd.d/`.

### 3. Configure the VM

Substitute your host values from step 2 and adjust the project-specific properties below before editing the domain XML:

| Setting | Kind | Details |
| --- | --- | --- |
| `<your-gpu-render-node>` | Host-specific | Stable render-node symlink from step 2 (example: `pci-0000:07:00.0-render`). |
| `<your-vulkan-icd>.json` | Host-specific (optional) | System ICD filename from step 2 (example: `radeon_icd.x86_64.json`). Omit `<qemu:commandline>` to let Vulkan pick its default ICD. |
| `refresh_rate` | Configurable | Initial refresh rate in milliHertz (example: `240000` for 240 Hz; `0` leaves it unset). |
| `x-venus-server-fdset` | Configurable | Any unused non-negative QMP `fdset-id` (example: `718`) to enable viewer-managed Venus startup. Omit or set `-1` to disable. |

Shut down the domain, back up its XML, and open it for editing:

```sh
DOMAIN=win10
virsh -c qemu:///system dumpxml "$DOMAIN" > "$DOMAIN-pre-venus.xml"
virsh -c qemu:///system edit "$DOMAIN"
```

Add `xmlns:qemu='http://libvirt.org/schemas/domain/qemu/1.0'` to `<domain>` if it is missing, then merge these elements:

```xml
<memoryBacking>
  <source type='memfd'/>
  <access mode='shared'/>
</memoryBacking>
```

```xml
<graphics type='dbus' p2p='yes'>
  <gl enable='yes' rendernode='/dev/dri/by-path/<your-gpu-render-node>'/>
</graphics>
<video>
  <model type='virtio' heads='1' primary='yes' device='virtio-vga-gl'>
    <acceleration accel3d='yes'/>
    <resolution x='2560' y='1440'/>
  </model>
  <alias name='ua-venus'/>
</video>
```

```xml
<qemu:commandline>
  <qemu:env name='VK_DRIVER_FILES' value='/usr/share/vulkan/icd.d/<your-vulkan-icd>.json'/>
</qemu:commandline>
<qemu:override>
  <qemu:device alias='ua-venus'>
    <qemu:frontend>
      <qemu:property name='blob' type='bool' value='true'/>
      <qemu:property name='venus' type='bool' value='true'/>
      <!-- FOR EXAMPLE: 4 GiB shared-memory aperture ( in bytes )  -->
      <qemu:property name='hostmem' type='unsigned' value='4294967296'/>
      <qemu:property name='refresh_rate' type='unsigned' value='240000'/>
      <qemu:property name='x-venus-server-fdset' type='signed' value='718'/>
    </qemu:frontend>
  </qemu:device>
</qemu:override>
```

When `x-venus-server-fdset` is enabled, start the VM through `virt-viewer-qt` rather than `virt-manager` (or `virsh start`). The viewer rejects managed-save images for Venus cold boots, and reuses the existing renderer if the VM is already running.

### 4. Install Yttrium

- Kernel-mode driver (`yttrium-virtio-gpu/`): follow the [Windows 11 24H2 EWDK build instructions](https://virtio-win.github.io/Development/Building-the-drivers-using-Windows-11-24H2-EWDK). Then follow [yttrium-virtio-gpu/README.md](https://github.com/Paladin-Tier-2/yttrium-virtio-gpu/blob/yttrium-wddm2/README.md) to disable Secure Boot and hibernation/Fast Startup, enable test signing (`bcdedit /set testsigning on`), trust `VirtIOTestCert.cer`, and install the driver in Device Manager.
- Direct3D 10/11 user-mode driver (`virtio-win-mesa/`): follow [virtio-win-mesa/src/gallium/winsys/yttrium/gdi/BUILDING.md](https://github.com/Paladin-Tier-2/virtio-win-mesa/blob/yttrium-experimental/src/gallium/winsys/yttrium/gdi/BUILDING.md) to cross-compile `viogpu_d3d10.dll` (x64 and x86 WOW64) on Linux without MSVC.

### 5. Configure refresh rate

1. Set `refresh_rate` in the domain XML to the initial rate in milliHertz (for example, `240000`). This controls the interval before the viewer connects.
2. Launch normally, including via Meta+O. Once visible, the viewer sends the window’s screen rate with the physical size. It follows screen and rate changes. To request a fixed rate, launch with `VQT_REFRESH_HZ=120` or `VQT_REFRESH_HZ=240`.
3. Install the pinned Yttrium kernel driver in Windows. It offers only the negotiated timing for the current host size, so Windows cannot restore a saved 60 Hz alternative on resize. Other resolutions retain their modes. Updating the viewer alone cannot enforce this on older drivers.

## Update an existing QEMU installation

Use a clean `qemu/` checkout at the committed submodule revision, Ninja and GNU `cp`. The updater requires a separate installed `qemu-system-x86_64` that you own, with no special mode bits. Pass the executable’s path directly, without a symlink. For the root-owned `/opt/qemu-vqt` installation shown above, repeat the [build and install steps](#1-build-qemu) instead.

The [installer](../scripts/deploy-qemu.py) targets `~/.local/libexec/virt-viewer-qt/qemu-system-x86_64` by default. For another user-owned installation, append `--target PATH` to each command. Run the commands from the viewer repository root.

```sh
python3 scripts/deploy-qemu.py deploy
```

The installer builds the committed QEMU submodule, runs the GPU submission test and checks the embedded Git revision. It preserves the file mode, group and access ACL when replacing the emulator. The domain XML and any viewer shortcuts stay unchanged.

### Verify QEMU

Compare the installed executable with the build.

```sh
python3 scripts/deploy-qemu.py check
```

Running VMs keep the old executable until you shut them down and start them again. For [Venus cold boots](#venus-cold-boot-sequence), start the VM through `virt-viewer-qt`.

### Roll back QEMU

Restore the previous executable, then shut down and start any VMs still running the replacement.

```sh
python3 scripts/deploy-qemu.py rollback
```

## Display options

| Variable | Default | Description |
| --- | --- | --- |
| `VQT_DMABUF3` | `1` | Set to `0` to disable DMABUF3 and force the legacy DMA-BUF listener. |
| `VQT_DIRECT_CAPTURE` | `1` | Set to `0` to force the private FBO snapshot path even at 1:1 pixel sizes. |
| `VQT_FRAME_PACING` | `1` | Set to `0` to paint every capture immediately, without deferring clustered partial updates. |
| `VQT_REFRESH_HZ` | `auto` | Unset, empty and `auto` follow the window’s screen. A numeric override must round to a Windows mode from 60 through 240 Hz. Invalid overrides stop startup. |
| `VQT_FRAME_TRACE` | `0` | Set to `1` to emit monotonic arrival, capture, reply, and presentation trace lines on stderr (parsed by `tools/scroll_trace.py`). |

## Implementation notes

Pinned submodule revisions and branches are tracked in [DEVELOPMENT.md](DEVELOPMENT.md#submodules).

- `virtio-win-mesa/` translates D3D10/11 to Vulkan (`d3d10umd` + Zink), serializes Venus commands, and passes them across WDDM (`D3DKMT`).
- `yttrium-virtio-gpu/` (`viogpu3d`) submits those Venus streams to QEMU and handles EDID, VSync, and modes up to 240 Hz.
- `qemu/` provides `virtio-vga-gl` with Venus blobs, DMABUF3, `UIInfo` refresh negotiation, and an 8 ms D-Bus refresh interval.

### Venus cold-boot sequence

QEMU needs the render-server socket ready before the guest initializes its GPU. On cold boot, `virt-viewer-qt` spawns `virgl_render_server` with a Unix `SOCK_SEQPACKET` pair, starts the domain paused, passes the peer FD through QMP `add-fd`, and resumes the guest.

![Venus cold-boot sequence](diagrams/venus-cold-boot.svg)

*(Source: [diagrams/venus-cold-boot.excalidraw](diagrams/venus-cold-boot.excalidraw))*

### Buffer reuse and synchronization

When QEMU advertises DMABUF3 (based on [Christian Hergert's prototype](https://blogs.gnome.org/chergert/2026/08/21/recent-developments-part-i/) and [LibMKS MR 53](https://gitlab.gnome.org/GNOME/libmks/-/merge_requests/53)), `virt-viewer-qt` imports each scanout buffer once and reuses it across frames. Older or stock QEMU builds fall back to legacy DMA-BUF automatically.

![DMABUF3 buffer lifecycle](diagrams/dmabuf3-lifecycle.svg)

*(Source: [diagrams/dmabuf3-lifecycle.excalidraw](diagrams/dmabuf3-lifecycle.excalidraw))*

- Direct capture draws straight into the widget FBO at 1:1 physical pixel size.
- Retained FBO snapshot runs under fractional scaling, during resizes, or when `VQT_DIRECT_CAPTURE=0`, avoiding blank repaints across buffer flips and mode changes.

### Scaling and frame pacing

`virt-viewer-qt` multiplies its logical Qt size by `devicePixelRatioF()` so the guest gets physical pixel dimensions under fractional Wayland scaling. It sends milliHertz via `UIInfo.Apply` or `SetUIInfo2`. For example, 239.913 Hz becomes 239913 mHz and a 240 Hz Windows mode. If the screen rate is unavailable or unsupported, the viewer logs an error and defers the update until the screen or rate changes. Legacy QEMU only accepts size via `SetUIInfo`. The viewer warns that refresh tracking is unavailable in that case. Yttrium emits a kernel warning if missing or invalid EDID forces 60 Hz.

When built with Qt's QPA headers, `wayland-client`, and `presentation-time`, the viewer reads the output refresh period from `wp_presentation` feedback. Clustered partial damage updates within one refresh wait 1 ms so they compose into one frame. Isolated and full-frame updates (and builds without presentation feedback) paint immediately.

## Limitations

Do not use 3D acceleration with untrusted guests. VirtIO GPU and `virglrenderer` are outside QEMU's security boundary.

The renderer imports the scanout as a `GL_TEXTURE_2D`. At the moment we advertise four formats (`XRGB8888`, `ARGB8888`, `XBGR8888`, `ABGR8888`), with one plane per buffer. The modifiers available depend on the host EGL driver. We leave out external-only modifiers since these would require a different texture target and shader.

Synchronization is implicit. To support explicit acquire fences we would first need to wait on the fence before sampling the texture. For now the listener rejects them. Cropped scanouts are not supported either.

Changing the resolution in Windows results in a brief black frame. The same happens when changing only the refresh rate.

Both Windows drivers are experimental and not WHQL-signed. Test signing (`bcdedit /set testsigning on`) is required.

The two `drm/virtio` damage-clip patches in [docs/patches/](patches/) are for Linux guests running damage-aware Wayland compositors. Don't bother applying these for a Windows guest; Windows uses the Yttrium WDDM driver.

## Rebuilding and updating the Mesa driver

Windows installs Yttrium (`viogpu3d.sys`) and both copies of Mesa (`viogpu_d3d10.dll`) as a single driver package. Updating the Git submodules or rebuilding the viewer leaves the installed Windows driver unchanged.

For a first installation, follow [Setup](#setup). If Yttrium is already installed and you have a configured target and release, go straight to [Updating an existing Windows guest](#updating-an-existing-windows-guest).

### Deployment prerequisites

- **Linux** needs Python 3.11+, Git, `pgrep`, libvirt Python bindings and permission to use the QEMU guest agent.
- **Windows** needs the x64 guest agent, Windows PowerShell, PnPUtil and test signing enabled. Full [verification](#verify-the-installed-driver) also requires OneNote.
- **Release** files live under `artifacts` at the relative paths in [manifest.toml](../drivers/manifest.toml). The public certificate accompanies the signed ZIP. Keep the private key on the signing machine.

### Configure the target and signing guest

The top-level settings in the untracked `drivers/local.toml` select the installation target. Set `uri` to the libvirt connection URI, `domain` to the guest name, `uuid` to its independently confirmed UUID and `artifacts` to a host directory outside the checkout. All four values are TOML strings. Use `--target PATH` for another guest.

To install the release in the repository manifest, omit `version` and `[signing]`. The manifest’s Mesa and Yttrium revisions must match the submodule commits pinned in this checkout. Building a new release requires a `[signing]` section for the Windows guest that holds the key and the host's extracted Windows SDK and WDK kits. Replace the example paths and domain names with your own. Obtain each UUID with `virsh -c qemu:///system domuuid DOMAIN`.

```toml
uri = "qemu:///system"
domain = "win10"
uuid = "<target UUID>"
artifacts = "~/.local/share/virt-viewer-qt/win10/refresh"
version = "<next four-part version>"

[signing]
uri = "qemu:///system"
domain = "<signing guest name>"
uuid = "<signing guest UUID>"
kits = "/path/to/extracted-kits"
tools = 'C:\ProgramData\VqtRefresh'
```

For a new build, commit your changes in the affected submodules and commit their updated pins in the viewer repository. Set `version` to an unused four-part version higher than both the base and installed versions. Usually you only need to increment the last number. The script reads the base ZIP from the repository manifest.

Start the signing guest before building. It needs the x64 guest agent, Inf2Cat and SignTool under `tools` or on PATH, and the trusted base signing certificate with its private key in `LocalMachine\My`. See [Build on Linux](#1-build-on-linux) for the cross-builds and kit layout.

For the project's headless lab only, set `lab = "~/Projects/virt-viewer-test"` in `[signing]` to let the script start `ytrial` using `syslab.py`. The script shuts down the lab only if it started it.

### Updating an existing Windows guest

Start Windows, save your work and disconnect all display clients, including the viewer. Leave the VM running. A live driver switch can crash QEMU while a viewer holds a display listener.

Run the deployment command from the repository root.

```sh
python3 scripts/deploy-mesa.py deploy
```

[deploy-mesa.py](../scripts/deploy-mesa.py) builds and signs a missing release, then validates the package, exports the current driver, installs the update, restarts Windows and verifies the binaries. It reuses an existing version only if the package matches the committed pins. If Windows already reports that version, the script checks the files without reinstalling.

After Windows restarts, [verify the installed driver](#verify-the-installed-driver). If deployment stops before it finishes, follow [Recover an interrupted upgrade](#recover-an-interrupted-upgrade).

### Verify the installed driver

Having the right files on disk isn't enough to tell us which build an application is using. Open OneNote in Windows, then run the verification command from the repository root.

```sh
python3 scripts/deploy-mesa.py verify
```

The script checks the kernel and both DLLs against the selected manifest, including the files loaded by `dwm` and OneNote. `System32` contains the 64-bit DLL and `SysWOW64` the 32-bit one.

Exit 0 requires all checks to pass, including OneNote. If `deploy`, `rollback` or `verify` reports `OneNote unverified` and exits with code `2`, open OneNote and run `verify` again. The driver change may already be complete.

### Driver development

![Mesa and Yttrium deployment from pinned sources through signing and installation in Windows](diagrams/mesa-deployment.svg)

*(Source: [diagrams/mesa-deployment.excalidraw](diagrams/mesa-deployment.excalidraw))*

#### 1. Build on Linux

Configure the two Meson cross-builds once using [BUILDING.md](https://github.com/Paladin-Tier-2/virtio-win-mesa/blob/yttrium-experimental/src/gallium/winsys/yttrium/gdi/BUILDING.md). Leave the current manifest in place as the base release.

The [build script](../scripts/graphics/mesa_release.py) checks both source trees against the committed pins and runs Ninja for both Mesa architectures. [build-yttrium.sh](../scripts/graphics/yttrium/build-yttrium.sh) builds the x64 kernel with Clang, clang-cl and Zig’s linker. The configured `kits` directory must contain the extracted `microsoft.windows.wdk.x64/c` and `microsoft.windows.sdk.cpp/c` kits (10.0.26100.0, with case-compatible headers). The build log is in `yttrium-virtio-gpu/build/x64/yttrium.log`.

The package reuses the base INF, Windows helper programs and other graphics libraries. Changes to those files require a new base from the [full driver build](#setup).

#### 2. Package on Windows

The guest agent transfers the base ZIP and staged files to Windows. [package-mesa.ps1](../scripts/graphics/windows/package-mesa.ps1) verifies the inputs, sets `DriverVer` and signs the kernel before generating and signing the catalog. Signing changes the kernel hash, so the generated manifest records the signed file. The host checks the returned files before publishing `driver.zip`, `signer.cer` and `manifest.toml` together under `artifacts/<version>/`.

#### 3. Test and promote

Run the deployment tests without a VM from the repository root.

```sh
python3 -m unittest discover -s tests
```

To build and sign a release without installing it, run `package`. Then check the selected package offline.

```sh
python3 scripts/deploy-mesa.py package
python3 scripts/deploy-mesa.py check
```

To test on another guest, [deploy the driver](#updating-an-existing-windows-guest) and [verify it](#verify-the-installed-driver) with `--target PATH` appended to both commands. Point `PATH` to a test configuration that selects the same artifacts and version. Test resizing and panning before deploying those same files with your normal configuration.

To promote the release as the repository default, copy its generated manifest to `drivers/manifest.toml`. No hash or commit ID needs retyping.

### Recover an interrupted upgrade

Restart Windows, disconnect all display clients and run the [deployment command](#updating-an-existing-windows-guest) again with the same target configuration, artifact directory and release version. The script checks the active driver, the previous driver in the store and the exported backup. If the upgrade succeeded, it completes the rollback record. If the original driver is still intact, it retries the same release using the verified backup. Keep the pending receipt if the checks fail.

### Roll back the Windows driver

Rollback requires the last upgrade receipt and the previous driver still staged in the Windows driver store. Save your work and disconnect all display clients. Leave the VM running.

```sh
python3 scripts/deploy-mesa.py rollback
```

The script removes the recorded upgrade, restarts Windows and checks the selected INF, version and binaries against the receipt.

**The exported backup is for manual recovery.** If the previous package is no longer staged, use Device Manager’s **Have Disk** option with the exported INF. The guest-specific rollback receipt under `artifacts` records the export path.
