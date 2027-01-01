# Maintenance scripts

These scripts update QEMU and Windows graphics drivers. They are not needed to rebuild or install the Qt viewer.

## Updating the viewer

From the repository root (`cd ..` if you are in `scripts/`), run:

```sh
cmake --build build -j$(nproc) && cmake --install build --prefix "$HOME/.local"
```

This uses the existing CMake configuration. Close the running viewer and launch the installed version with Meta+O. For the initial build, see [Build and install](../README.md#build-and-install).

## Updating other components

Run these only when you intend to update the corresponding component, from the repository root.

| Component | Command | When to use |
| --- | --- | --- |
| QEMU | `python3 scripts/deploy-qemu.py deploy` | Rebuild and replace an existing user-local QEMU installation from the committed submodule pin. Shut down and start the VM to use it. |
| Windows graphics drivers | `python3 scripts/deploy-mesa.py deploy` | Build/sign a missing selected release and install the Yttrium/Mesa driver package. Leave Windows running and disconnect all display clients first. The script restarts Windows. |
| Windows clipboard agent | `./guest/deploy.py install` | Update the existing clipboard agent, independently of the graphics drivers and viewer. |

For QEMU, use `check` to verify the installed executable against the build or `rollback` to restore the previous executable. For graphics drivers, use `package` to build/sign without installing, `check` to validate the package offline, `verify` to check the guest and `rollback` to recover the previous driver. See [QEMU build and deployment](../docs/accelerated-display.md#1-build-qemu), [graphics driver deployment](../docs/accelerated-display.md#rebuilding-and-updating-the-mesa-driver) and [clipboard agent updates](../docs/DEVELOPMENT.md#updating-the-windows-clipboard-agent) for prerequisites and recovery procedures.

## Supporting files

These are used by the deployment tools. They are not additional steps in the normal update workflow.

| File | Purpose |
| --- | --- |
| `mesa_release.py` | Build, stage and validate the graphics driver release. |
| `build-yttrium.sh` | Cross-build the x64 Yttrium kernel driver. |
| `package-mesa.ps1` | Package and sign the drivers on the Windows signing machine. |
| `mesa-guest.ps1` | Inspect, install and recover the driver package inside the Windows guest. |
| `guest_agent.py` | Host-side QEMU guest-agent commands and file transfers. |
| `yttrium-ports.s` | Assembly helpers linked into the Yttrium kernel driver. |
