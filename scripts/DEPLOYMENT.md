# Deployment tools

`deploy-qemu.py` updates the host emulator. `deploy-mesa.py` updates the Windows graphics driver package (Yttrium and Mesa). The viewer uses the separate [CMake build and install workflow](../README.md#build-and-install).

Run the following commands from the repository root.

## QEMU

```sh
python3 scripts/deploy-qemu.py deploy
```

Builds the pinned QEMU revision and replaces the existing user-local emulator. A running VM continues using the old executable until it is shut down and started again. Use `check` to compare the installed executable with the build and `rollback` to restore the previous executable. See [QEMU deployment](../docs/accelerated-display.md#1-build-qemu).

## Windows graphics drivers

```sh
python3 scripts/deploy-mesa.py deploy
```

Deploys the release selected in `drivers/local.toml`, building and signing it if necessary. Disconnect all display clients and leave Windows running before deployment. The script restarts the guest. Use `package` to build and sign without installing, `check` to validate the local package, `verify` to check the installed driver and `rollback` to restore the previous driver. See [driver deployment](../docs/accelerated-display.md#rebuilding-and-updating-the-mesa-driver) for configuration and prerequisites.

The graphics deployment workflow uses the following files:

| File | Role |
| --- | --- |
| `mesa_release.py` | Driver builds, staging and release validation |
| `build-yttrium.sh` | x64 Yttrium kernel cross-build |
| `yttrium-ports.s` | Port I/O routines for the kernel build |
| `package-mesa.ps1` | Windows driver packaging and signing |
| `mesa-guest.ps1` | Driver inspection, installation and recovery in the guest |
| `guest_agent.py` | QEMU guest-agent transport |
