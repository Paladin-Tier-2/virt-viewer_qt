#!/usr/bin/env python3
"""Build and manage the Windows clipboard agent via an existing QEMU Guest Agent."""

import argparse
import base64
import hashlib
import json
from pathlib import Path
import re
import sys
import time
import uuid

import libvirt
import libvirt_qemu


ROOT = Path(__file__).resolve().parent
SOURCES = ("ClipboardHtml.cs", "ClipboardSync.cs", "GuestAgent.cs", "Program.cs",
           "Wire.cs", "Tests/TestWire.cs")


def agent(vm, operation, **args):
    request = json.dumps({"execute": "guest-" + operation, "arguments": args})
    response = json.loads(libvirt_qemu.qemuAgentCommand(vm, request, 20, 0))
    if "error" in response:
        raise RuntimeError(response["error"]["desc"])
    return response["return"]


def powershell(vm, command):
    # Use the same commands as the native installer without changing execution policy.
    command = """$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
try {
""" + command + """
} catch {
    [Console]::Error.WriteLine($_.Exception.Message)
    exit 1
}"""
    encoded = base64.b64encode(command.encode("utf-16le")).decode("ascii")
    if len(encoded) > 32000:
        raise ValueError("PowerShell command exceeds Windows command-line limit")
    proc = agent(vm, "exec", path="powershell.exe",
                 arg=["-NoProfile", "-NonInteractive", "-EncodedCommand", encoded],
                 **{"capture-output": True})
    deadline = time.monotonic() + 120
    while time.monotonic() < deadline:
        time.sleep(0.5)
        status = agent(vm, "exec-status", pid=proc["pid"])
        if not status["exited"]:
            continue
        output = base64.b64decode(status.get("out-data", "")).decode(errors="replace").strip()
        if output:
            print(output)
        if status.get("exitcode") != 0:
            error = base64.b64decode(status.get("err-data", "")).decode(errors="replace")
            raise RuntimeError(error.strip() or "Guest command failed")
        return
    raise TimeoutError("Guest command may still be running. Verify before retrying.")


def upload(vm, path, data):
    handle = agent(vm, "file-open", path=path, mode="wb")
    try:
        for i in range(0, len(data), 16384):
            chunk = data[i:i + 16384]
            result = agent(vm, "file-write", handle=handle,
                           **{"buf-b64": base64.b64encode(chunk).decode("ascii")})
            if result["count"] != len(chunk):
                raise OSError("Short write to " + path)
        agent(vm, "file-flush", handle=handle)
    finally:
        agent(vm, "file-close", handle=handle)


def run(vm, action, thumbprint):
    deploy = (ROOT / "deploy.ps1").read_text(encoding="utf-8")
    if action in ("verify", "rollback"):
        powershell(vm, "& {\n" + deploy + "\n} -Mode " + action)
        return

    # Program Files keeps unprivileged users from substituting compiler inputs.
    stage = "C:\\Program Files\\VirtViewerQt\\Clipboard\\stage-" + uuid.uuid4().hex
    powershell(vm, f"New-Item -ItemType Directory -Path '{stage}\\Tests' | Out-Null")
    cleanup = f"Remove-Item -LiteralPath '{stage}' -Recurse -Force"
    try:
        commands = [f"$src = '{stage}'"]
        for name in SOURCES:
            data = (ROOT / name).read_bytes()
            path = stage + "\\" + name.replace("/", "\\")
            upload(vm, path, data)
            digest = hashlib.sha256(data).hexdigest()
            commands.append(
                f"if ((Get-FileHash -LiteralPath '{path}' -Algorithm SHA256).Hash "
                f"-ne '{digest}') {{ throw 'Transfer mismatch for {name}' }}"
            )
        build = (ROOT / "build.ps1").read_text(encoding="utf-8")
        commands.append("$compile = {\n" + build + "\n}")
        if action == "test":
            fixture = (ROOT / "Tests/TestDeploy.ps1").read_text(encoding="utf-8")
            commands.append("& $compile -SourceDirectory $src -OutputDirectory $src")
            commands.append("& {\n" + fixture + "\n} -Sandbox $src -Deploy {\n" + deploy + "\n}")
        else:
            signing = f" -SigningThumbprint {thumbprint}" if thumbprint else ""
            commands.append("& {\n" + deploy + "\n} -Mode Install -BuildCommand $compile "
                            "-SourceDirectory $src" + signing)
    except Exception:
        powershell(vm, cleanup)
        raise
    # Clean up in Windows even if the host disconnects after guest-exec.
    powershell(vm, "try {\n" + "\n".join(commands) + "\n} finally { " + cleanup + " }")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=("test", "install", "verify", "rollback"))
    parser.add_argument("--domain", default="win10", help="already running libvirt guest")
    parser.add_argument("--signing-thumbprint", help="machine certificate for install")
    args = parser.parse_args()
    if args.signing_thumbprint and (args.action != "install" or not re.fullmatch(
            r"[0-9A-Fa-f]{40}", args.signing_thumbprint)):
        parser.error("Supply a 40-digit hexadecimal certificate thumbprint with install only")
    conn = libvirt.open("qemu:///system")
    try:
        vm = conn.lookupByName(args.domain)
        if vm.state()[0] != libvirt.VIR_DOMAIN_RUNNING:
            raise RuntimeError("Start the VM through the installed viewer and sign in first.")
        agent(vm, "ping")
        run(vm, args.action, args.signing_thumbprint)
    finally:
        conn.close()


if __name__ == "__main__":
    try:
        main()
    except (libvirt.libvirtError, OSError, RuntimeError, ValueError) as error:
        sys.exit(str(error))
