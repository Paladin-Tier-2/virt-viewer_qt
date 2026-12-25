#!/usr/bin/env python3
"""Check, deploy, verify or roll back a Windows Mesa release."""

import argparse
import json
import subprocess
import sys
import time
import tomllib
import uuid
from pathlib import Path

from guest_agent import Guest
from mesa_release import MANIFEST, MEMBERS, ROOT, check_package

GUEST_SCRIPT = Path(__file__).with_name("mesa-guest.ps1")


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


def restart_and_verify(guest: Guest, boot: int, expected: dict) -> int:
    """Wait for a new Windows session before checking the driver used by DWM."""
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
            return verify(state, expected)
    raise TimeoutError("New Windows desktop unavailable. Check login and run verify.")


def check_viewer_closed():
    """Refuse a driver switch while a local viewer could hold the display listener."""
    result = subprocess.run(
        ["pgrep", "-x", "virt-viewer-qt"], check=False, stdout=subprocess.DEVNULL
    )
    if result.returncode != 1:
        raise RuntimeError(
            "Close the viewer and leave Windows running before switching drivers"
        )


def save_receipt(path: Path, receipt: dict):
    """Replace the rollback record only after the complete file has been written."""
    temp = path.with_suffix(".tmp")
    temp.write_text(json.dumps(receipt, indent=2))
    temp.replace(path)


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
    if state["version"] == expected["version"]:
        return verify(state, expected)
    current = tuple(map(int, state["version"].split(".")))
    requested = tuple(map(int, expected["version"].split(".")))
    if current >= requested:
        raise RuntimeError("Refusing downgrade. Use rollback.")
    if state["error"] != 0:
        raise RuntimeError("Fix the existing display device error first")

    check_viewer_closed()
    token = uuid.uuid4().hex
    stage = "C:\\Windows\\Temp\\VQT" + token
    archive, cert = package
    previous = {key: state[key] for key in ("version", "inf", "device", *MEMBERS)}
    target = {"device": state["device"], "inf": state["inf"]}
    pending = receipt_path.with_suffix(".pending.json")

    guest.call("prepare", stage=stage)
    try:
        guest.upload(stage + "\\driver.zip", archive)
        guest.upload(stage + "\\signer.cer", cert)
        backup = guest.call("backup", id=token, previous=previous, **target)
        print(f"Exported {state['inf']} to {backup}", flush=True)

        # Leave the last successful receipt intact if Windows rejects the package.
        receipt = {
            "id": token,
            "previous": previous,
            "backup": backup,
            "expected": expected,
        }
        check_viewer_closed()
        save_receipt(pending, receipt)
        new_inf = guest.call(
            "install",
            stage=stage,
            archive=expected["archive"],
            version=release["version"],
            signer=release["signer"],
            **target,
        )
        if not new_inf or new_inf == state["inf"]:
            raise RuntimeError("Windows did not switch packages. Inspect PnP ranking.")
        expected.update(device=state["device"], inf=new_inf)
        save_receipt(receipt_path, receipt)
        pending.unlink()
    finally:
        try:
            guest.call("cleanup", stage=stage)
        except (RuntimeError, OSError, guest.agent_error) as error:
            print(
                f"Could not remove guest staging folder {stage}: {error}",
                file=sys.stderr,
            )

    return restart_and_verify(guest, state["boot"], expected)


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

    check_viewer_closed()
    guest.call(
        "rollback",
        id=receipt["id"],
        previous=previous,
        device=state["device"],
        inf=state["inf"],
    )
    return restart_and_verify(guest, state["boot"], previous)


def main(argv=None) -> int:
    """Validate local inputs before opening a guest connection for live commands."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=["check", "deploy", "verify", "rollback"])
    parser.add_argument("--target", type=Path, default=ROOT / "drivers/local.toml")
    parser.add_argument("--manifest", type=Path, default=MANIFEST)
    args = parser.parse_args(argv)
    target = tomllib.loads(args.target.read_text())
    artifacts = Path(target["artifacts"]).expanduser()
    receipt = artifacts / f"rollback-{uuid.UUID(target['uuid'])}.json"
    if (
        args.action in ("deploy", "rollback")
        and receipt.with_suffix(".pending.json").exists()
    ):
        raise RuntimeError(
            "Unfinished upgrade. Check the pending receipt and verify the active driver first."
        )
    if args.action == "rollback":
        record = json.loads(receipt.read_text())
        guest = Guest(target, GUEST_SCRIPT)
        return rollback(guest, guest.call("status"), record)

    manifest = tomllib.loads(args.manifest.read_text())
    if args.action == "verify":
        guest = Guest(target, GUEST_SCRIPT)
        expected = {"version": manifest["release"]["version"], **manifest["sha256"]}
        return verify(guest.call("status"), expected)

    package = check_package(manifest, artifacts)
    print(
        "Local package checks passed. Windows validates signatures during installation."
    )
    if args.action == "check":
        return 0
    guest = Guest(target, GUEST_SCRIPT)
    return deploy(guest, guest.call("status"), manifest, package, receipt)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as error:  # noqa: BLE001 - include optional libvirt errors at the CLI boundary
        sys.exit(f"Deployment stopped: {error}")
