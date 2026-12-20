# Accelerated Windows display

## Reference configuration

The consolidated graphics stack is tracked via root Git submodules in this
repository:

- `qemu/` (`baseline/dbus-refresh-8ms` at [`e67bc30`](https://github.com/Paladin-Tier-2/qemu/commit/e67bc30df6a545a5c00b8759495457c6c1038d8f))
- `yttrium-virtio-gpu/` (`yttrium-wddm2` at [`e1372943`](https://github.com/Paladin-Tier-2/yttrium-virtio-gpu/commit/e1372943c2c0121df7c755c1c1a48a60ff7c295f), 240 Hz WDDM KMD)
- `virtio-win-mesa/` (`yttrium-experimental` at [`e9c9d0e6`](https://github.com/Paladin-Tier-2/virtio-win-mesa/commit/e9c9d0e66b45435819625cfd4fe72ee956f3681e), Direct3D 10/11 UMD with sliding-window vertex upload fix, packaged as driver `100.2026.11.5`)
- `qemu-usb-ptp/` (`main` at [`3216798`](https://github.com/Paladin-Tier-2/qemu-usb-ptp/commit/32167982282e90376792a38e41960d3e99846d9a), authoritative PTP source)

The initial 60 Hz lab comparison below measured viewer `c88278f`, QEMU
`e67bc30` and baseline [Yttrium 100.2026.11.1](https://github.com/arehnman/yttrium-virtio-gpu/releases/tag/yttrium-experimental-2026-11-02).
Windows 10 x64 build 19045 ran on 2 vCPUs and 4 GiB. A private disk and
firmware copy kept test signing and the prototype driver confined to the lab.

QEMU used shared memfd RAM, virtio-vga-gl, blob resources, Venus, a 4 GiB
host memory window and D-Bus with EGL on the Radeon 680M. The Vulkan worker
used RADV on the same GPU. In the libvirt run, the launcher started the stock
virgl render server over a private Unix sequenced-packet socket. It passed
the peer to the paused guest with QMP add-fd and matched the returned set to
`x-venus-server-fdset` before resuming the guest. The standard renderer
launcher remains available for standalone QEMU.

The display-only driver exposed the Microsoft Basic Render Driver even for
a D3D11 hardware request. Yttrium selected adapter 1af4:1050, loaded the
VirtIO D3D user-mode driver and rendered eight solid colors to a 257 × 113
target with exact staging readback. Guest Vulkan reported RADV on the 680M.
The renderer's AMD graphics engine was active during OneNote scrolling.

## Transport and fallback

[Christian Hergert's prototype](https://blogs.gnome.org/chergert/2026/08/21/recent-developments-part-i/)
and [LibMKS MR 53](https://gitlab.gnome.org/GNOME/libmks/-/merge_requests/53)
define the starting point for the experimental DMABUF3 listener. The viewer
registers supported single-plane RGB layouts, keeps a private snapshot across
flips and releases each source after its GPU read fence. Registration avoids
repeated EGL imports. The snapshot still copies pixels when damage arrives.

- Set `VQT_DMABUF3=0` to compare legacy DMA-BUF delivery. An older QEMU
  automatically uses the original listener.
- Set `VQT_DIRECT_CAPTURE=0` to compare the private texture path at matching
  pixel sizes. Fractional scale and resize can use that path automatically.
- Set `VQT_REFRESH_HZ=120` to request 120 Hz, or `auto` to follow the host
  screen. Unset it for size-only updates. The viewer prefers UIInfo.Apply,
  then SetUIInfo2, then SetUIInfo. QEMU accepted 120000 mHz, while the
  released Windows driver and DWM still ran at 60 Hz.
- Set `VQT_FRAME_TRACE=1` for monotonic arrival, capture, producer reply
  and compositor timestamps. A private Wayland compositor and independent
  guest input channels keep these tests separate from ordinary sessions.

## OneNote measurements

The workload scrolled a local 900-line page at 2560 × 1440. Each continuous
run sent 140 Qt wheel events down and 140 up, 16 ms apart, through the viewer.
KWin provided Wayland feedback on a virtual 239.91 Hz output at 125% scale.
Values are median / 95th percentile in milliseconds during input.

In three standalone runs per configuration, the display-only driver delivered
updates every 31.34 / 47.30 ms. Yttrium with the QEMU active-buffer fix
delivered them every 16.84 / 17.46 ms. Keeping the last complete snapshot
across flips removed intermediate blank repaints and reduced arrival to
presentation from 7.25 / 9.18 to 4.12 / 5.92 ms with the legacy listener.

A separate libvirt comparison alternated the listener on one accelerated
guest, with four runs per path after warmup. These runs used the same
snapshot handling and QEMU binary.

| Measurement | Legacy DMA-BUF | DMABUF3 |
| --- | ---: | ---: |
| Presented updates during input | 1,061 | 1,062 |
| EGL imports per full run | 285–287 | 4 |
| Arrival to producer reply | 1.04 / 1.44 | 0.98 / 1.30 |
| Arrival to KWin presentation | 3.81 / 5.96 | 3.15 / 5.77 |
| Presentation interval | 16.67 / 20.84 | 16.67 / 16.67 |
| Longest presentation interval | 37.51 | 33.35 |
| Median viewer CPU, percent of one core | 10.63 | 9.05 |

At 513 ms between inputs, the first large presented update followed each
wheel event by 47.67 / 54.75 ms on the legacy path and 47.12 / 55.63 ms on
DMABUF3. That proximity estimate cannot identify the exact OneNote frame
caused by a particular event. The main gain here was less repeated import
work. The input measurement shows no clear change.

In a separate GDI test, a pixel counter identified all 48 wheel events at
the compositor, with 39.35 / 47.74 ms from Qt input to virtual presentation.
All 72 counters also arrived while switching between 2560 × 1440,
1600 × 900 and 1920 × 1080. The incoming image briefly went black during
Windows mode changes. These measurements exclude the physical input device
and display panel.
