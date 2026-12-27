"""Run a PowerShell helper and transfer files through the QEMU guest agent."""

import base64
import json
import time
from pathlib import Path

POWERSHELL = r"C:\Windows\System32\WindowsPowerShell\v1.0\powershell.exe"


def powershell_arguments(script: str, request: dict) -> list[str]:
    """Pass the request as JSON data, keeping paths and names out of PowerShell syntax."""
    payload = base64.b64encode(json.dumps(request).encode()).decode()
    preamble = f"$request = ConvertFrom-Json ([Text.Encoding]::UTF8.GetString([Convert]::FromBase64String('{payload}')))"
    # A script with a param() block must start in its own scope.
    command = base64.b64encode(
        f"{preamble}\n& {{\n{script}\n}}".encode("utf-16le")
    ).decode()
    if len(command) >= 32000:
        raise ValueError("Guest command exceeds the Windows command line limit")
    return ["-NoProfile", "-NonInteractive", "-EncodedCommand", command]


class Guest:
    """One running Windows guest, selected by both domain name and UUID."""

    def __init__(self, target: dict, script: Path):
        """Check the target and agent before allowing any guest operations."""
        import libvirt
        import libvirt_qemu

        self.script = script.read_text()
        self.connection = libvirt.open(target["uri"])
        self.vm = self.connection.lookupByName(target["domain"])
        if self.vm.UUIDString() != target["uuid"]:
            raise RuntimeError("Guest UUID mismatch")
        if not self.vm.isActive():
            raise RuntimeError(f"Start {target['domain']} first")
        self.send = libvirt_qemu.qemuAgentCommand
        self.agent_error = libvirt.libvirtError
        self.reboot_mode = libvirt.VIR_DOMAIN_REBOOT_GUEST_AGENT
        self.agent("ping")

    def agent(self, command: str, **args):
        """Send a single QGA command and return its decoded result."""
        data = json.dumps({"execute": "guest-" + command, "arguments": args})
        reply = json.loads(self.send(self.vm, data, 15, 0))
        if "error" in reply:
            raise RuntimeError(reply["error"])
        return reply["return"]

    def upload(self, path: str, data: bytes):
        """Write a guest file in chunks and reject partial writes."""
        handle = self.agent("file-open", path=path, mode="wb")
        try:
            for offset in range(0, len(data), 32768):
                chunk = data[offset : offset + 32768]
                encoded = base64.b64encode(chunk).decode()
                result = self.agent("file-write", handle=handle, **{"buf-b64": encoded})
                if result["count"] != len(chunk):
                    raise OSError(f"Incomplete upload to {path}")
        finally:
            self.agent("file-close", handle=handle)

    def download(self, path: str) -> bytes:
        """Read a guest file in chunks and close the handle even on failure."""
        handle = self.agent("file-open", path=path, mode="rb")
        data = bytearray()
        try:
            while True:
                part = self.agent("file-read", handle=handle, count=131072)
                chunk = base64.b64decode(part.get("buf-b64", ""), validate=True)
                if len(chunk) != part["count"] or (not chunk and not part["eof"]):
                    raise OSError(f"Incomplete download from {path}")
                data.extend(chunk)
                if part["eof"]:
                    return bytes(data)
        finally:
            self.agent("file-close", handle=handle)

    def call(self, action: str, **params):
        """Run one helper action and wait up to three minutes for its JSON result."""
        args = powershell_arguments(self.script, {"action": action, **params})
        process = self.agent(
            "exec", path=POWERSHELL, arg=args, **{"capture-output": True}
        )
        deadline = time.monotonic() + 180
        while time.monotonic() < deadline:
            status = self.agent("exec-status", pid=process["pid"])
            if not status["exited"]:
                time.sleep(0.3)
                continue
            output = base64.b64decode(status.get("out-data", "")).decode(
                errors="replace"
            )
            if status.get("exitcode") != 0:
                error = base64.b64decode(status.get("err-data", "")).decode(
                    errors="replace"
                )
                raise RuntimeError(f"{action} failed: {error or output}")
            return json.loads(output)["result"]
        raise TimeoutError(f"{action} timed out. Inspect guest state before retrying.")

    def reboot(self):
        """Request a graceful Windows restart through the guest agent."""
        self.vm.reboot(self.reboot_mode)
