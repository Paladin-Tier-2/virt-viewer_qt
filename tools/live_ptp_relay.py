#!/usr/bin/env python3
"""Relay local PTP1 contact frames to the experimentally verified USB device."""

import argparse
import os
import select
import socket
import struct
import time
from pathlib import Path

from poc_usbredir_ptp import UsbRedirPtpDevice, load_hqa_blob

FRAME_SIZE = 36
MAX_QUEUED_BYTES = 64 * FRAME_SIZE
REPORT_PERIOD = 0.004
WATCHDOG_SECONDS = 0.4
PAD_WIDTH_MM = 400
PAD_HEIGHT_MM = 300
UNITS_PER_MM = 20


def decode_contacts(frame: bytes) -> list[tuple[bool, bool, int, float, float]]:
    """Validate the PTP1 wire format and convert logical units to millimetres."""
    if (len(frame) != FRAME_SIZE or frame[:5] != b"PTP1\x01" or
            frame[5] > 5 or frame[6] != 0 or frame[7] & ~1 or frame[35] != 0):
        raise ValueError("Invalid PTP1 frame header")
    count = frame[5]
    if any(frame[10 + count * 5:35]):
        raise ValueError("Nonzero unused contact slots")
    contacts = []
    ids = set()
    for index in range(count):
        flags, x, y = struct.unpack_from("<BHH", frame, 10 + index * 5)
        cid = (flags >> 2) & 15
        if (flags & 0xC0 or cid in ids or
                x > PAD_WIDTH_MM * UNITS_PER_MM or y > PAD_HEIGHT_MM * UNITS_PER_MM):
            raise ValueError("Invalid PTP1 contact")
        ids.add(cid)
        contacts.append((bool(flags & 1), bool(flags & 2), cid, x / UNITS_PER_MM, y / UNITS_PER_MM))
    return contacts


def ready(device: UsbRedirPtpDevice) -> bool:
    """Check Windows' selected input mode and interrupt endpoint state."""
    return device.intr_active and device.input_mode == 3 and bool(device.surface_switch)


def cancel_contacts(device: UsbRedirPtpDevice, active: list) -> None:
    """Cancel contacts without producing a synthetic tap on relay failure."""
    if not active or not ready(device):
        return
    device.send_ptp_frame([(False, True, cid, x, y) for _, _, cid, x, y in active])
    device.pump(REPORT_PERIOD)
    if ready(device):
        device.send_ptp_frame([(False, False, cid, x, y) for _, _, cid, x, y in active])
        device.pump(REPORT_PERIOD)


def relay(device: UsbRedirPtpDevice, listener: socket.socket) -> None:
    """Serve one viewer; pace HID reports and release contacts on disconnect."""
    connection = None
    pending = bytearray()
    active = []
    last_frame = time.monotonic()

    def disconnect(reason: str) -> None:
        nonlocal connection, active
        print(f"[relay] {reason}", flush=True)
        if connection is not None:
            connection.close()
            connection = None
        pending.clear()
        try:
            cancel_contacts(device, active)
        finally:
            active = []

    try:
        while True:
            device.pump(REPORT_PERIOD)
            if connection is not None and not ready(device):
                disconnect("USB device not ready; restart the viewer after enumeration")
            readers = [listener] + ([connection] if connection is not None else [])
            readable, _, _ = select.select(readers, [], [], 0)
            if listener in readable:
                peer, _ = listener.accept()
                if connection is not None or not ready(device):
                    peer.close()
                else:
                    connection = peer
                    connection.setblocking(False)
                    print("[relay] Viewer connected", flush=True)
            if connection is not None and connection in readable:
                try:
                    chunk = connection.recv(MAX_QUEUED_BYTES)
                except BlockingIOError:
                    chunk = None
                except ConnectionResetError:
                    chunk = b""
                if chunk == b"":
                    disconnect("Viewer disconnected")
                elif chunk:
                    pending.extend(chunk)
                    if len(pending) > MAX_QUEUED_BYTES:
                        disconnect("PTP queue overflow")
            if connection is not None and len(pending) >= FRAME_SIZE:
                frame = bytes(pending[:FRAME_SIZE])
                del pending[:FRAME_SIZE]
                try:
                    contacts = decode_contacts(frame)
                except ValueError as error:
                    disconnect(str(error))
                    continue
                if not ready(device):
                    disconnect("USB device became unavailable")
                    continue
                device.send_ptp_frame(contacts)
                active = [contact for contact in contacts if contact[1]]
                last_frame = time.monotonic()
            if active and time.monotonic() - last_frame >= WATCHDOG_SECONDS:
                disconnect("Contact watchdog expired")
    finally:
        if connection is not None or active:
            disconnect("Relay exiting")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=int, default=47292)
    args = parser.parse_args()
    runtime = os.environ.get("XDG_RUNTIME_DIR")
    if not runtime:
        parser.error("XDG_RUNTIME_DIR must be set")
    path = Path(runtime) / "vqt-ptp-relay.sock"
    if path.exists() or path.is_symlink():
        parser.error(f"Socket {path} already exists; stop the old relay first")
    device = UsbRedirPtpDevice("127.0.0.1", args.port, PAD_WIDTH_MM, PAD_HEIGHT_MM, 0, load_hqa_blob(None))
    listener = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    bound = False
    try:
        print("Waiting for Windows Precision Touchpad mode...", flush=True)
        deadline = time.monotonic() + 30
        while time.monotonic() < deadline and not ready(device):
            device.pump(0.25)
        if not ready(device):
            raise RuntimeError("Windows did not enable the touchpad within 30 seconds")
        # Runtime directory is private to this user; socket permissions add a second check.
        listener.bind(str(path))
        bound = True
        path.chmod(0o600)
        listener.listen(1)
        print(f"[relay] Ready: mode=3, socket={path}", flush=True)
        relay(device, listener)
    except KeyboardInterrupt:
        pass
    finally:
        listener.close()
        if bound:
            path.unlink(missing_ok=True)
        device.sock.close()


if __name__ == "__main__":
    main()
