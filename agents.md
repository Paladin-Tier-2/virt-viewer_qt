# Project Engineering Rules

## Architecture and organization

- Maintain one canonical checkout per project.
- Use Git branches and temporary worktrees for experiments.
- Consolidate completed work and clean up redundant worktrees.
- Do not accumulate independent clones, deployment directories or duplicated infrastructure.
- Keep VM disks, backups and generated artifacts separate from source repositories.
- Reuse existing infrastructure before creating new scripts or services.
- Keep `~/Projects/virt-viewer-test` as a separate standalone workspace for VM disks, driver packaging media and headless test harnesses.

## Graphics stack submodules

The graphics and input stack is consolidated as root Git submodules in `~/Projects/virt-viewer_qt`:

- `qemu/` (`Paladin-Tier-2/qemu`, `baseline/dbus-refresh-8ms`) — custom QEMU with Venus, DMABUF3, 8 ms D-Bus refresh, wheel support and integrated PTP device.
- `yttrium-virtio-gpu/` (`Paladin-Tier-2/yttrium-virtio-gpu`, `yttrium-wddm2`) — Windows WDDM kernel-mode driver (`viogpu3d.sys`) with 240 Hz timing support.
- `virtio-win-mesa/` (`Paladin-Tier-2/virtio-win-mesa`, `yttrium-experimental`) — Windows Direct3D 10/11 user-mode driver (`viogpu_d3d10.dll`); build instructions live in `virtio-win-mesa/src/gallium/winsys/yttrium/gdi/BUILDING.md`.
- `qemu-usb-ptp/` (`Paladin-Tier-2/qemu-usb-ptp`, `main`) — authoritative source for the native USB Precision Touchpad device, HID descriptor generator, unit tests and libvirt XML tools.

Rules for submodule development and synchronization:

- Develop, build, test, commit and push changes independently inside each submodule's own repository (preserving its upstream remotes and history), then update the pinned submodule commit in `virt-viewer_qt`.
- Keep compiled build outputs inside each submodule's gitignored `build/` directory, never in agent scratch folders.
- **`qemu-usb-ptp` authoritative-source invariant**: `qemu/hw/usb/{dev-ptp.c,ptp-protocol.h,ptp-descriptor.h}` is a generated/synced copy of `qemu-usb-ptp/`. Never edit PTP device or protocol files directly in `qemu/`; modify and test them in `qemu-usb-ptp/` first, commit/push `qemu-usb-ptp/`, then resync via `python3 qemu-usb-ptp/tools/install_qemu_ptp.py --replace qemu`.

## Installation contract

The canonical viewer build and installation workflow is:

```bash
cd ~/Projects/virt-viewer_qt
cmake --build build -j$(nproc)
cmake --install build --prefix "$HOME/.local"
```

This workflow must remain functional after every change.

Meta+O must launch the installed application with the configured Windows VM and all supported acceleration and input features.

Any necessary runtime infrastructure must be integrated into the permanent project and its installation mechanism.

Do not bypass this contract through manually copied binaries, modified desktop entries, external experimental launchers or hardcoded temporary paths.

Do not change the user's established development, installation or launch workflow without explicit approval.

## Git

- Prefer small, logically separated commits.
- Use short, past-tense commit messages.
- Preserve upstream authorship and licensing.
- Consolidate validated changes before beginning unrelated experiments.
- Never leave the installed application dependent on a disposable worktree.

## Engineering discipline

- Optimize measured bottlenecks, not hypothetical ones.
- Prefer architectural simplicity over additional abstraction and infrastructure.
- Preserve substantial explanatory comments for genuinely complex code.
- Do not expand the task into unrelated investigations.
- Avoid redundant benchmarks, repeated validation and unnecessarily verbose tool output.
- Checkpoint meaningful progress before beginning expensive experiments.

A task is not complete merely because the implementation works. It must also fit the existing project structure and remain maintainable through the normal build, installation and launch workflow.

## Resource efficiency and scope control

- Treat inference usage and execution time as limited engineering resources.
- Reuse established installation, deployment and testing infrastructure.
- Do not create elaborate migration frameworks for routine local upgrades.
- Perform verification proportional to the risk of the change.
- Do not repeatedly validate already established results.
- Avoid excessive polling, redundant tool calls and large diagnostic outputs.
- Prioritize the requested engineering objective over peripheral improvements.
- Make routine, reversible engineering decisions autonomously.

## Engineering and investigation principles

- Prioritize hypotheses using observed symptoms, component maturity, recent changes and application-specific behavior.
- Do not give every theoretically possible cause equal investigative priority.
- Use the cheapest decisive experiment before undertaking extensive diagnostics.
- Once a component has been reasonably ruled out, do not repeatedly investigate it without contradictory evidence.
- Prefer minimal reproducible tests over exhaustive system-wide comparisons.
- Distinguish command generation, command transport, execution and presentation.
- When investigating performance, examine data copies, ownership transitions, synchronization points, blocking operations and scheduling boundaries.
- Measure actual bottlenecks before optimizing.
- Limit tool output to information relevant to the current hypothesis.
- Preserve valuable source code, regression tests and build instructions in version control. Agent scratch directories must never be the sole location of important deliverables.

