# Commands

Run these commands from the repository root. For the viewer itself, see [Build and install](../README.md#build-and-install).

## QEMU

| Command | Action |
| --- | --- |
| `python3 scripts/deploy-qemu.py deploy` | Build the pinned QEMU revision and replace the installed emulator. |
| `python3 scripts/deploy-qemu.py check` | Compare the installed emulator with the build. |
| `python3 scripts/deploy-qemu.py rollback` | Restore the previous emulator. |

A running VM uses the old executable until shutdown and startup. See [QEMU deployment](../docs/accelerated-display.md#1-build-qemu) for the installation path and options.

## Windows graphics drivers

Set the release in `drivers/local.toml`. Before installing or rolling back a driver, disconnect all display clients and leave Windows running. Driver installation restarts Windows.

| Command | Action |
| --- | --- |
| `python3 scripts/deploy-mesa.py package` | Build and sign a driver package. |
| `python3 scripts/deploy-mesa.py check` | Check the local package. |
| `python3 scripts/deploy-mesa.py deploy` | Install the selected Yttrium and Mesa release. Build and sign it if missing. |
| `python3 scripts/deploy-mesa.py verify` | Check the installed driver and loaded files. |
| `python3 scripts/deploy-mesa.py rollback` | Restore the previous driver. |

See [driver deployment](../docs/accelerated-display.md#rebuilding-and-updating-the-mesa-driver) for prerequisites and recovery.

## Build and deployment helpers

| File | Purpose |
| --- | --- |
| `mesa_release.py` | Build, stage and check driver releases. |
| `build-yttrium.sh` | Cross-build the x64 Yttrium kernel driver. |
| `yttrium-ports.s` | Port I/O routines for the kernel build. |
| `package-mesa.ps1` | Package and sign drivers in Windows. |
| `mesa-guest.ps1` | Check, install and restore drivers in the guest. |
| `guest_agent.py` | Send commands and transfer files through the QEMU guest agent. |
