#!/usr/bin/env python3
"""Build and atomically update an existing user-local QEMU installation."""

import argparse
import fcntl
import filecmp
import os
import shutil
import stat
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
QEMU = ROOT / "qemu"
BUILD = QEMU / "build"
BINARY = "qemu-system-x86_64"
TARGET = Path.home() / ".local/libexec/virt-viewer-qt" / BINARY


def version(binary: Path) -> str:
    """Read the emulator's embedded build identifier."""
    output = subprocess.check_output([binary, "--version"], text=True)
    if not output.startswith("QEMU emulator version "):
        raise ValueError(f"Unexpected emulator: {binary}")
    return output.splitlines()[0]


def check_source() -> str:
    """Require the clean submodule revision pinned by the viewer."""
    pin = subprocess.check_output(["git", "rev-parse", "HEAD:qemu"], cwd=ROOT)
    head = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=QEMU)
    if head != pin or subprocess.check_output(
        ["git", "status", "--porcelain"], cwd=QEMU
    ):
        raise ValueError("Use a clean QEMU checkout at the committed submodule pin")
    return subprocess.check_output(
        ["git", "describe", "--match", "v*", "--dirty"], cwd=QEMU, text=True
    ).strip()


def build() -> Path:
    """Rebuild the pinned emulator and run the project's GPU submission test."""
    revision = check_source()
    if not (BUILD / "build.ninja").exists():
        BUILD.mkdir(exist_ok=True)
        subprocess.run(
            [
                "../configure",
                f"--prefix={BUILD / 'install'}",
                "--target-list=x86_64-softmmu",
                "--enable-kvm",
                "--enable-dbus-display",
                "--enable-opengl",
                "--enable-virglrenderer",
                "--disable-docs",
                "--disable-debug-info",
            ],
            cwd=BUILD,
            check=True,
        )
    if f"SRC_PATH={QEMU}" not in (BUILD / "config-host.mak").read_text().splitlines():
        raise ValueError("Reconfigure qemu/build in this checkout")
    test = "tests/unit/test-virtio-gpu-submit"
    subprocess.run(["ninja", BINARY, test], cwd=BUILD, check=True)
    subprocess.run([BUILD / test], cwd=BUILD, check=True)
    binary = BUILD / BINARY
    if check_source() != revision or f"({revision})" not in version(binary):
        raise ValueError("Built QEMU does not match the pinned source")
    return binary


def install(source: Path, target: Path):
    """Keep the old inode for rollback and replace the executable in one rename."""
    if filecmp.cmp(source, target, shallow=False):
        print("Already installed.")
        return
    original = target.stat()
    backup = target.with_name(target.name + ".previous")
    with tempfile.TemporaryDirectory(dir=target.parent) as tmp:
        staged = Path(tmp) / BINARY
        shutil.copyfile(source, staged)
        if staged.stat().st_gid != original.st_gid:
            try:
                os.chown(staged, -1, original.st_gid)
            except PermissionError as error:
                raise PermissionError(
                    f"Cannot preserve group {original.st_gid} on {target}"
                ) from error
        # GNU cp preserves the destination installation's extended POSIX ACL as well.
        subprocess.run(
            ["cp", "--attributes-only", "--preserve=mode", target, staged], check=True
        )
        if not filecmp.cmp(staged, source, shallow=False) or version(staged) != version(
            source
        ):
            raise OSError("Staged QEMU verification failed")
        old = Path(tmp) / "previous"
        os.link(target, old)
        old.replace(backup)
        staged.replace(target)
    print(f"Installed {target}. Previous executable: {backup}")


def update(action: str, target: Path):
    """Only update existing user-owned QEMU installations outside the build tree."""
    if (
        target.name != BINARY
        or target.is_symlink()
        or not target.is_file()
        or ((BUILD / BINARY).exists() and target.samefile(BUILD / BINARY))
    ):
        raise ValueError("Expected a separate, existing QEMU executable")
    if (
        target.stat().st_uid != os.getuid()
        or stat.S_IMODE(target.stat().st_mode) & 0o7000
    ):
        raise ValueError("Expected a user-owned emulator without special mode bits")
    current = version(target)
    previous = target.with_name(target.name + ".previous")
    if previous.is_symlink() or (
        previous.exists()
        and (
            not previous.is_file()
            or previous.stat().st_uid != os.getuid()
            or previous.stat().st_mode & 0o7000
        )
    ):
        raise ValueError(f"Unsafe backup path: {previous}")
    if action == "rollback":
        if not previous.exists():
            raise ValueError("No previous QEMU installation")
        print(f"Restoring {version(previous)}")
        previous.replace(target)
    elif action == "deploy":
        install(build(), target)
    else:
        revision = check_source()
        print(f"Expected {revision}")
        print(f"Installed {current}")
        if f"({revision})" not in current or not filecmp.cmp(
            BUILD / BINARY, target, shallow=False
        ):
            raise ValueError("Installed emulator differs from the pinned build")
        return
    print(version(target))


def main():
    """Update the local emulator without changing libvirt or restarting a VM."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=["deploy", "check", "rollback"])
    parser.add_argument(
        "--target", type=Path, default=TARGET, help="existing emulator path"
    )
    args = parser.parse_args()
    directory = os.open(args.target.parent, os.O_DIRECTORY)
    try:
        fcntl.flock(directory, fcntl.LOCK_EX | fcntl.LOCK_NB)
        update(args.action, args.target.absolute())
    finally:
        os.close(directory)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        sys.exit(f"QEMU deployment stopped: {error}")
