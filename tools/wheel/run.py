#!/usr/bin/env python3
"""Exercise the Qt to QEMU wheel path against a diskless guest."""
import argparse
import array
import json
import os
from pathlib import Path
import socket
import subprocess
import tempfile
import time
from analyze import analyze

root = Path(__file__).resolve().parents[2]
build = root / "build"
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("device", choices=["tablet", "wheel", "mouse"])
parser.add_argument("--qemu", type=Path, default=root.parent / "qemu-refresh/build/qemu-system-x86_64")
parser.add_argument("--kernel", default="/boot/vmlinuz-" + os.uname().release)
parser.add_argument("--gain", type=float, default=1.0)
parser.add_argument("--period", type=int, default=12)
mode = parser.add_mutually_exclusive_group()
mode.add_argument("--replay", type=Path, help="replay elapsed-ms and angle pairs on a Wayland touchpad seat")
mode.add_argument("--live", action="store_true")
mode.add_argument("--detents", action="store_true", help="send only whole wheel clicks")
args = parser.parse_args()
if not 1 <= args.period <= 1000 or not 0.1 <= args.gain <= 10:
    parser.error("invalid sample period or gain")
run = Path(tempfile.mkdtemp(prefix="wheel-" + args.device + "-", dir=build))
print(run, flush=True)
serial = run / "guest.log"
qmp = run / "qmp"
cmd = [str(args.qemu), "-machine", "pc-q35-9.2,accel=kvm", "-cpu", "host",
       "-m", "512", "-nic", "none", "-display", "dbus,p2p=on",
       "-device", "virtio-tablet-pci", "-device", "qemu-xhci",
       "-serial", f"file:{serial}", "-monitor", "none",
       "-qmp", f"unix:{qmp},server=on,wait=off", "-kernel", args.kernel,
       "-initrd", str(build / "wheel.cpio"), "-append", "console=ttyS0 quiet panic=-1"]
if args.device != "tablet":
    options = ",wheel-only=on" if args.device == "wheel" else ""
    cmd.extend(["-device", f"usb-mouse{options},pcap={run}/mouse.pcap"])
if args.replay:
    # Private test socket. Never connect a replay to the user's touchpad service.
    (run / "ptp.ini").write_text(f"[native]\nsocket={run}/ptp\n")
    cmd.extend(["-chardev", f"socket,id=ptp,path={run}/ptp,server=on,wait=off",
                "-device", "usb-ptp,chardev=ptp"])
if (args.qemu.parent.parent / "pc-bios").is_dir():
    cmd.extend(["-L", str(args.qemu.parent.parent / "pc-bios")])

with subprocess.Popen(cmd) as vm:
    try:
        for i in range(200):
            if serial.exists() and "READY" in serial.read_text(errors="replace"):
                break
            if vm.poll() is not None:
                raise RuntimeError("guest exited")
            time.sleep(.1)
        else:
            raise TimeoutError(serial.read_text(errors="replace"))
        with socket.socket(socket.AF_UNIX) as control, control.makefile("rb") as source:
            control.settimeout(8)
            control.connect(str(qmp))
            if "QMP" not in json.loads(source.readline()):
                raise RuntimeError("missing QMP greeting")

            def request(op, fd=None, **data):
                ancillary = [] if fd is None else [
                    (socket.SOL_SOCKET, socket.SCM_RIGHTS, array.array("i", [fd]))]
                packet = {"execute": op, "arguments": data}
                control.sendmsg([json.dumps(packet).encode() + b"\n"], ancillary)
                while True:
                    message = json.loads(source.readline())
                    if "return" in message:
                        return message["return"]
                    if "error" in message:
                        raise RuntimeError(message["error"])

            request("qmp_capabilities")
            mice = request("query-mice")
            if args.device == "mouse":
                index = next(m["index"] for m in mice if m["name"] == "QEMU HID Mouse")
                request("human-monitor-command", **{"command-line": f"mouse_set {index}"})
                mice = request("query-mice")
                if not any(m["current"] and m["index"] == index for m in mice):
                    raise RuntimeError("USB mouse was not selected")
            print(mice, flush=True)
            server, client = socket.socketpair()
            with server, client, (run / "qt.log").open("w") as log:
                request("getfd", server.fileno(), fdname="wheel")
                request("add_client", protocol="@dbus-display", fdname="wheel")
                server.close()
                env = dict(os.environ, VQT_WHEEL_TRACE="1")
                if args.detents:
                    env["VQT_PROBE_DETENTS"] = "1"
                if args.replay:
                    env.update(QT_QPA_PLATFORM="wayland", VQT_PROBE_REPLAY=str(args.replay),
                               VQT_PROBE_INI=str(run / "ptp.ini"))
                elif not args.live:
                    env["QT_QPA_PLATFORM"] = "offscreen"
                subprocess.run([build / "wheel_probe", str(client.fileno()), str(args.gain),
                                "replay" if args.replay else "live" if args.live else str(args.period)],
                               env=env, pass_fds=(client.fileno(),), stderr=log,
                               timeout=110, check=True)
            time.sleep(.3)
            request("quit")
    finally:
        if vm.poll() is None:
            vm.terminate()

(run / "settings.json").write_text(json.dumps({
    "device": args.device, "qemu": str(args.qemu), "gain": args.gain,
    "mode": "replay" if args.replay else "live" if args.live else "detents" if args.detents else "mixed",
    "period": None if args.live or args.replay else args.period,
}, indent=2))
if args.replay:
    lines = (run / "qt.log").read_text().splitlines()
    incoming = [row.split()[2] for row in lines if row.startswith("input ")]
    routed = [row.split()[4] for row in lines if row.startswith("wheel ")]
    print(next(row for row in lines if row.startswith("seat ")))
    if not incoming or incoming != routed:
        raise SystemExit(f"Only {len(routed)} of {len(incoming)} samples took the wheel route")
analyze(run, None if args.live else args.device, args.gain)
