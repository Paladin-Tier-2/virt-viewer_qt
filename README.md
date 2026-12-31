# virt-viewer-qt

A native Qt 6 viewer for QEMU/KVM virtual machines using QEMU's D-Bus display
interface instead of SPICE or VNC. This bad boy can target Linux/Wayland hosts running
accelerated Windows guests (with experimental paravirtualized drivers), with direct DMA-BUF presentation and native laptop touchpad input (optional), where `virt-viewer` falls back to GTK/SPICE and emulated mouse wheels.

<p align="center">
  <img width="800" alt="virt-viewer-qt"
       src="https://github.com/user-attachments/assets/3aec06b9-9e06-42fe-bb62-2d7b98051593" />
</p>

Press **F10** to toggle the Wayland presentation overlay. It shows FPS, average and maximum frame time over the last 100 intervals. Orange bars mark gaps longer than 1.5 refresh periods. A pause of 500 ms starts a fresh sample on the next frame.

Each F10 session saves presentation feedback to `~/.cache/virt-viewer-qt/frames/` (or under `$XDG_CACHE_HOME`). Subtract consecutive distinct positive `presented_us` timestamps to get frame intervals in microseconds. Discarded frames have a separate flag and no presentation timestamp.

While F10 is on, a matching `.csv.trace` records input activity, DMA-BUF arrivals, snapshot submission, fence replies, Qt paint/composition/swap and Wayland feedback. Run `python3 tools/scroll_trace.py PATH.csv.trace` to compare matching frames during active input. The first timestamp on each line is the viewer’s monotonic event time in microseconds. The `presented` value is the compositor’s presentation time.

## Features

- Hardware-accelerated Windows graphics through VirtIO GPU and Vulkan/Venus, without GPU passthrough.
- Extended Yttrium WDDM driver with refresh rates tested up to **240 Hz**.
- Dynamic guest resolution rescaling with fractional scaling support.  
- DMA-BUF and DMABUF3 (thank you, Christian Hergert) rendering over the D-Bus display interface.
- Native Windows Precision Touchpad support with smooth panning, inertia, and pinch-to-zoom.
- High-resolution mouse scrolling with configurable sensitivity.
- Bidirectional text and image clipboard synchronization.

### Why?
Because the GTK virt-viewer honestly leaves a lot to be desired after using it for a year with KDE. For example, sometimes it will refuse to launch at the correct resolution and launch at the lowest res Windows can default to because fractional scaling scares it.

## Build and install

Since some of the implementation is scattered across multiple projects where PRs can take a while, I have pinned my forks as submodules here. Choose what you need.
```sh
git clone --recurse-submodules https://github.com/Paladin-Tier-2/virt-viewer_qt.git
cd virt-viewer_qt
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
cmake --install build --prefix "$HOME/.local"
```

## Acknowledgements

- [Åke Rehnman](https://github.com/arehnman) for [Yttrium](https://github.com/arehnman/yttrium-virtio-gpu), making hardware-accelerated Windows guests possible without GPU passthrough.
- [Christian Hergert](https://github.com/chergert) for [DMABUF3 and D-Bus display improvements](https://blogs.gnome.org/chergert/2026/08/21/recent-developments-part-i/).
- [Mikhail Malyshev](https://github.com/rucoder) for EDID parsing and VSync improvements ([#1740](https://github.com/virtio-win/kvm-guest-drivers-windows/pull/1740), [#1735](https://github.com/virtio-win/kvm-guest-drivers-windows/pull/1735)).
- [Ngo Quoc Dat](https://github.com/datlechin) for refresh-rate-aware display modes ([#1767](https://github.com/virtio-win/kvm-guest-drivers-windows/pull/1767)).

The latter two contributions were adapted to Yttrium's accelerated WDDM driver in [this PR](https://github.com/Paladin-Tier-2/yttrium-virtio-gpu/pull/1), with refresh rates tested up to 240 Hz.

And ofc to the QEMU, Mesa, virglrenderer, and VirtIO-Win contributors.

## Documentation

- [docs/SETUP.md](docs/SETUP.md) — dependencies, VM XML, input settings, and clipboard agent
- [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md) — graphics stack submodules, PTP sync workflow, clangd setup, and diagnostics
- [docs/accelerated-display.md](docs/accelerated-display.md) — accelerated display architecture, Venus startup, Yttrium setup, and display options
- [Mesa deployment](docs/accelerated-display.md#rebuilding-and-updating-the-mesa-driver) — install, verify and roll back the Windows graphics driver
- [tools/wheel/README.md](tools/wheel/README.md) — physical mouse wheel harness and protocol notes
