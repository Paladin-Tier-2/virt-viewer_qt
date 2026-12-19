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
parser.add_argument("--qemu", type=Path, default=root.parent / "qemu-wheel/build/qemu-system-x86_64")
parser.add_argument("--kernel", default="/boot/vmlinuz-" + os.uname().release)
parser.add_argument("--pace", action="store_true", help="spread whole clicks over time")
parser.add_argument("--gain", type=float, default=1.0)
parser.add_argument("--period", type=int, default=12)
mode = parser.add_mutually_exclusive_group()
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
    cmd.extend(["-device", "usb-mouse,wheel-only=on" if args.device == "wheel" else "usb-mouse"])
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
            print(request("query-mice"), flush=True)
            server, client = socket.socketpair()
            with server, client, (run / "qt.log").open("w") as log:
                request("getfd", server.fileno(), fdname="wheel")
                request("add_client", protocol="@dbus-display", fdname="wheel")
                server.close()
                env = dict(os.environ, VQT_WHEEL_TRACE="1", VQT_WHEEL_PACE=str(int(args.pace)))
                if args.detents:
                    env["VQT_PROBE_DETENTS"] = "1"
                if not args.live:
                    env["QT_QPA_PLATFORM"] = "offscreen"
                subprocess.run([build / "wheel_probe", str(client.fileno()), str(args.gain),
                                "live" if args.live else str(args.period)],
                               env=env, pass_fds=(client.fileno(),), stderr=log,
                               timeout=110, check=True)
            time.sleep(.3)
            request("quit")
    finally:
        if vm.poll() is None:
            vm.terminate()

(run / "settings.json").write_text(json.dumps({
    "pace": args.pace, "device": args.device, "qemu": str(args.qemu), "gain": args.gain,
    "mode": "live" if args.live else "detents" if args.detents else "mixed",
    "period": None if args.live else args.period,
}, indent=2))
analyze(run, None if args.live else args.device, args.gain)
