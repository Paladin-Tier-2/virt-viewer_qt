#!/usr/bin/env python3
"""Build, sign, deploy, verify or roll back Yttrium and Mesa on Windows."""

import argparse
import hashlib
import json
import os
import re
import subprocess
import sys
import time
import tomllib
import uuid
from pathlib import Path

from graphics.guest_agent import Guest
from graphics.mesa_release import MANIFEST, MEMBERS, ROOT, check_package, package_release

GUEST_SCRIPT = Path(__file__).resolve().parent / "graphics/windows/mesa-guest.ps1"


def verify(state: dict, expected: dict) -> int:
    """Check installed and in-use files. Return 2 if OneNote has not loaded Mesa."""
    if state["error"] != 0:
        raise RuntimeError(f"Display device error {state['error']}")
    for key in ("version", *MEMBERS):
        if state[key].lower() != expected[key].lower():
            raise RuntimeError(
                f"{key} mismatch. Check the package before reinstalling."
            )
    for key in ("device", "inf"):
        if key in expected and state[key] != expected[key]:
            raise RuntimeError(f"Unexpected {key}")

    consumers = set()
    for module in state["modules"]:
        arch = "x86" if "\\syswow64\\" in module["path"].lower() else "x64"
        if module["hash"].lower() != expected[arch].lower():
            raise RuntimeError(f"{module['name']} module mismatch")
        consumers.add(module["name"].lower())

    if "dwm" not in consumers:
        raise RuntimeError("DWM verification incomplete. Sign in and run verify.")
    print(
        f"Verified {state['version']} ({state['inf']}), kernel, both DLLs and DWM. {state['hz']} Hz."
    )
    if "onenote" not in consumers:
        print("OneNote unverified. Open OneNote and run verify.", file=sys.stderr)
        return 2
    print("OneNote module file verified.")
    return 0


def restart(guest: Guest, boot: int) -> dict:
    """Return the first driver snapshot with DWM running after a Windows restart."""
    print("Restarting Windows…", flush=True)
    guest.reboot()
    deadline = time.monotonic() + 240
    while time.monotonic() < deadline:
        time.sleep(5)
        try:
            state = guest.call("status")
        except (guest.agent_error, RuntimeError):
            continue
        if state["boot"] != boot and any(
            m["name"].lower() == "dwm" for m in state["modules"]
        ):
            return state
    raise TimeoutError(
        "New Windows desktop unavailable. Check login and driver status."
    )


def check_viewer_closed(guest: Guest):
    """Block attached or unidentified viewers, including ones still starting up."""
    result = subprocess.run(
        ["pgrep", "-x", "virt-viewer-qt"], check=False, capture_output=True, text=True
    )
    if result.returncode == 1:
        return
    result.check_returncode()

    # claimViewer() in viewer_instance.cpp owns one abstract socket per URI/domain.
    # Only exempt a process that owns the socket of a different running VM.
    uri = guest.connection.getURI()
    other_sockets = set()
    for domain in guest.connection.listAllDomains():
        if domain.isActive() and domain.UUIDString() != guest.vm.UUIDString():
            key = hashlib.sha256(f"{uri}\0{domain.name()}".encode()).hexdigest()
            other_sockets.add(f"@vqt-{os.getuid()}-{key}")
    listeners = set()
    for line in Path("/proc/net/unix").read_text().splitlines():
        fields = line.split()
        if len(fields) == 8 and fields[3] == "00010000" and fields[7] in other_sockets:
            listeners.add(f"socket:[{fields[6]}]")
    for pid in result.stdout.split():
        if not any(
            os.readlink(fd) in listeners for fd in Path(f"/proc/{pid}/fd").iterdir()
        ):
            raise RuntimeError(
                "Close the viewer and leave Windows running before switching drivers"
            )


def save_receipt(path: Path, receipt: dict):
    """Replace the rollback record only after the complete file has been written."""
    temp = path.with_suffix(".tmp")
    temp.write_text(json.dumps(receipt, indent=2))
    temp.replace(path)


def finish_upgrade(
    guest: Guest, state: dict, path: Path, expected: dict, *, recovery: bool
) -> int:
    """Record the selected INF only once Windows has restarted with the upgrade."""
    pending = path.with_suffix(".pending.json")
    receipt = json.loads(pending.read_text())
    previous = receipt["previous"]
    if (
        receipt["expected"] != expected
        or state["device"] != previous["device"]
        or state["inf"] == previous["inf"]
        or state["version"] != expected["version"]
    ):
        raise RuntimeError(
            f"Unfinished upgrade. Active driver or release differs from {pending}"
        )

    if recovery:
        # A previous invocation may have stopped before the reboot or driver switch.
        if not guest.call(
            "confirm",
            id=receipt["id"],
            previous=previous,
            device=state["device"],
            inf=state["inf"],
        ):
            raise RuntimeError("Could not confirm the previous driver backup")
        result = verify(state, expected)

    # Keep rollback available if a fresh installation fails binary verification.
    receipt["expected"].update(device=state["device"], inf=state["inf"])
    save_receipt(path, receipt)
    pending.unlink()
    if recovery:
        print("Recovered the rollback record without reinstalling the driver.")
        return result
    return verify(state, expected)


def deploy(
    guest: Guest,
    state: dict,
    manifest: dict,
    package: tuple[bytes, bytes],
    receipt_path: Path,
) -> int:
    """Back up and upgrade an older driver, or verify an existing installation."""
    release = manifest["release"]
    expected = {"version": release["version"], **manifest["sha256"]}
    pending = receipt_path.with_suffix(".pending.json")
    previous = {key: state[key] for key in ("version", "inf", "device", *MEMBERS)}
    target = {"device": state["device"], "inf": state["inf"]}
    receipt = None
    if pending.exists():
        receipt = json.loads(pending.read_text())
        if receipt["previous"] != previous or receipt["expected"] != expected:
            return finish_upgrade(guest, state, receipt_path, expected, recovery=True)
        # A failed install may still have queued file replacements for reboot.
        if state["boot"] == receipt.get("boot"):
            raise RuntimeError(
                "Unfinished upgrade. Restart Windows before retrying deploy."
            )
        if not guest.call("confirm", id=receipt["id"], previous=previous, **target):
            raise RuntimeError("Could not verify the original backup")
    if state["version"] == expected["version"]:
        return verify(state, expected)
    current = tuple(map(int, state["version"].split(".")))
    requested = tuple(map(int, expected["version"].split(".")))
    if current >= requested:
        raise RuntimeError("Refusing downgrade. Use rollback.")
    if state["error"] != 0:
        raise RuntimeError("Fix the existing display device error first")

    check_viewer_closed(guest)
    token = uuid.uuid4().hex
    stage = "C:\\Windows\\Temp\\VQT" + token
    archive, cert = package

    guest.call("prepare", stage=stage)
    try:
        guest.upload(stage + "\\driver.zip", archive)
        guest.upload(stage + "\\signer.cer", cert)
        if receipt is None:
            backup = guest.call("backup", id=token, previous=previous, **target)
            print(f"Exported {state['inf']} to {backup}", flush=True)
            receipt = {
                "id": token,
                "previous": previous,
                "backup": backup,
                "expected": expected,
            }

        # Leave the last successful receipt intact if Windows rejects the package.
        receipt["boot"] = state["boot"]
        check_viewer_closed(guest)
        save_receipt(pending, receipt)
        guest.call(
            "install",
            stage=stage,
            archive=expected["archive"],
            signer=release["signer"],
            **target,
        )
    finally:
        try:
            guest.call("cleanup", stage=stage)
        except (RuntimeError, OSError, guest.agent_error) as error:
            print(
                f"Could not remove guest staging folder {stage}: {error}",
                file=sys.stderr,
            )

    # PnP can accept the package before the active device reports the new INF.
    installed = restart(guest, state["boot"])
    return finish_upgrade(guest, installed, receipt_path, expected, recovery=False)


def rollback(guest: Guest, state: dict, receipt: dict) -> int:
    """Remove only the recorded upgrade and verify Windows reselected the staged driver."""
    previous = receipt["previous"]
    installed = receipt["expected"]
    if "inf" not in installed:
        raise RuntimeError(
            "Incomplete installation record. Inspect the exported driver first."
        )
    if (
        state["device"] != previous["device"]
        or state["inf"] != installed["inf"]
        or state["version"] != installed["version"]
        or state["inf"] == previous["inf"]
    ):
        raise RuntimeError("Active driver does not match the recorded upgrade")

    check_viewer_closed(guest)
    guest.call(
        "rollback",
        id=receipt["id"],
        previous=previous,
        device=state["device"],
        inf=state["inf"],
    )
    return verify(restart(guest, state["boot"]), previous)


def select_manifest(target: dict, artifacts: Path, action: str) -> dict:
    """Use the pinned release unless local.toml selects a versioned package."""
    base = tomllib.loads(MANIFEST.read_text())
    version = target.get("version", base["release"]["version"])
    if (
        not isinstance(version, str)
        or not re.fullmatch(r"[0-9]{1,5}(\.[0-9]{1,5}){3}", version)
        or any(
            int(part) > 65535 or str(int(part)) != part for part in version.split(".")
        )
    ):
        raise ValueError("Set version to a four-part string in local.toml")
    if version == base["release"]["version"] and action != "package":
        return base

    path = artifacts / version / "manifest.toml"
    if action == "package" or (action == "deploy" and not path.parent.exists()):
        package_release(target, artifacts, version)
    selected = tomllib.loads(path.read_text())
    if (
        selected["release"]["version"] != version
        or selected["sha256"]["certificate"] != base["sha256"]["certificate"]
    ):
        raise ValueError("Selected release version or signing certificate differs")
    return selected


def main(argv=None) -> int:
    """Validate local inputs before opening a guest connection for live commands."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "action", choices=["package", "check", "deploy", "verify", "rollback"]
    )
    parser.add_argument("--target", type=Path, default=ROOT / "drivers/local.toml")
    parser.add_argument("--manifest", type=Path)
    args = parser.parse_args(argv)
    target = tomllib.loads(args.target.read_text())
    artifacts = Path(target["artifacts"]).expanduser()
    receipt = artifacts / f"rollback-{uuid.UUID(target['uuid'])}.json"
    if args.action == "rollback":
        if receipt.with_suffix(".pending.json").exists():
            raise RuntimeError(
                "Unfinished upgrade. Run deploy to confirm the installed driver first."
            )
        record = json.loads(receipt.read_text())
        guest = Guest(target, GUEST_SCRIPT)
        return rollback(guest, guest.call("status"), record)

    if args.manifest and args.action == "package":
        parser.error(
            "package uses version from local.toml and generates its own manifest"
        )
    if args.manifest:
        manifest = tomllib.loads(args.manifest.read_text())
    else:
        action = args.action
        if action == "deploy" and receipt.with_suffix(".pending.json").exists():
            action = "check"
        manifest = select_manifest(target, artifacts, action)
    if args.action == "verify":
        guest = Guest(target, GUEST_SCRIPT)
        expected = {"version": manifest["release"]["version"], **manifest["sha256"]}
        return verify(guest.call("status"), expected)

    package = check_package(manifest, artifacts)
    print(
        "Local package checks passed. Windows validates signatures during installation."
    )
    if args.action in ("check", "package"):
        print(
            f"Release {manifest['release']['version']}: {artifacts / manifest['release']['archive']}"
        )
        return 0
    print(
        f"Selected {manifest['release']['version']} for {target['domain']}", flush=True
    )
    guest = Guest(target, GUEST_SCRIPT)
    return deploy(guest, guest.call("status"), manifest, package, receipt)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as error:  # noqa: BLE001 - include optional libvirt errors at the CLI boundary
        sys.exit(f"Deployment stopped: {error}")
