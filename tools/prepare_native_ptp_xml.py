#!/usr/bin/env python3
"""Generate a candidate libvirt XML; never modify a domain or start a VM."""
import argparse
import re
from pathlib import Path
import xml.etree.ElementTree as ET

QEMU = "http://libvirt.org/schemas/domain/qemu/1.0"


def prepare(source: Path, emulator: Path, port: int) -> str:
    for _, (prefix, uri) in ET.iterparse(source, events=("start-ns",)):
        # ElementTree reserves ns0, ns1, ... for generated prefixes.
        if not re.fullmatch(r"ns\d+", prefix):
            ET.register_namespace(prefix, uri)
    ET.register_namespace("qemu", QEMU)
    domain = ET.parse(source).getroot()
    devices = domain.find("devices")
    if devices is None or devices.find("emulator") is None:
        raise ValueError("Expected libvirt domain XML with an emulator")
    devices.find("emulator").text = str(emulator)
    # Only remove the experimental usbredir device; preserve other USB devices.
    for device in list(devices.findall("redirdev")):
        endpoint = device.find("source")
        if device.get("type") == "tcp" and endpoint is not None and (
            endpoint.get("host") == "127.0.0.1" and endpoint.get("service") == "47292"
        ):
            devices.remove(device)
    commandline = domain.find(f"{{{QEMU}}}commandline")
    if commandline is None:
        commandline = ET.SubElement(domain, f"{{{QEMU}}}commandline")
    existing = [node.get("value", "") for node in commandline]
    if any("vqt-ptp-transport" in arg or "usb-ptp" in arg for arg in existing):
        raise ValueError("Native PTP arguments already present")
    for value in ("-chardev", f"socket,id=vqt-ptp-transport,host=127.0.0.1,port={port},server=on,wait=off,nodelay=on",
                  "-device", "usb-ptp,id=vqt-ptp0,chardev=vqt-ptp-transport,width-mm=400,height-mm=300,units-per-mm=20,poll-interval-ms=4,watchdog-ms=400"):
        ET.SubElement(commandline, f"{{{QEMU}}}arg", {"value": value})
    ET.indent(domain, space="  ")
    return ET.tostring(domain, encoding="unicode") + "\n"


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--emulator", type=Path, default=Path("/opt/qemu-ptp/bin/qemu-system-x86_64"))
    parser.add_argument("--port", type=int, default=47293)
    args = parser.parse_args()
    if not 1024 <= args.port <= 65535:
        parser.error("port must be 1024–65535")
    if args.source.resolve() == args.output.resolve() or args.output.exists():
        parser.error("output must be a new file, not the original XML")
    args.output.write_text(prepare(args.source, args.emulator, args.port))
    print(f"Created {args.output}; inspect before virsh define.")
