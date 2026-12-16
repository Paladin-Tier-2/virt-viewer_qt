#!/usr/bin/env python3
"""Install the experimental native device in a separate QEMU 11.1.3 checkout.

Generate the descriptor from the exact live-tested Python prototype, rather
than maintaining two hand-written HID byte arrays.
"""
import argparse
from pathlib import Path
from poc_usbredir_ptp import build_hid_report_descriptor

ROOT = Path(__file__).resolve().parents[1]
ANCHOR = "system_ss.add(when: 'CONFIG_USB_HID', if_true: files('dev-hid.c'))"
ADDITION = "system_ss.add(when: 'CONFIG_USB_HID', if_true: files('dev-ptp.c'))"


def descriptor_header() -> str:
    """Emit the tested descriptor and per-axis geometry offsets."""
    defaults = build_hid_report_descriptor(4000, 3000, 8000, 6000)
    markers = (0x1234, 0x2345, 0x3456, 0x4567)
    probe = build_hid_report_descriptor(*markers)
    assert len(probe) == len(defaults) == 640
    offsets = []
    for value in markers:
        needle = value.to_bytes(2, "little")
        positions = [i for i in range(len(probe) - 1) if probe[i:i+2] == needle]
        if len(positions) != 5:
            raise RuntimeError("Descriptor geometry layout changed")
        offsets.append(positions)
    rows = ["    " + ", ".join(f"0x{b:02x}" for b in defaults[i:i+12]) + ","
            for i in range(0, len(defaults), 12)]
    code = ["/* Generated from tools/poc_usbredir_ptp.py; do not edit. */",
            "#ifndef VQT_PTP_DESCRIPTOR_H", "#define VQT_PTP_DESCRIPTOR_H",
            '#include "ptp-protocol.h"',
            "static const uint8_t ptp_descriptor_template[] = {",
            *rows, "};",
            "static inline void ptp_make_descriptor(uint8_t *out, uint16_t width,",
            "    uint16_t height, uint16_t max_x, uint16_t max_y)", "{",
            "    memcpy(out, ptp_descriptor_template, sizeof(ptp_descriptor_template));"]
    for field, positions in zip(("width", "height", "max_x", "max_y"), offsets):
        code.extend(f"    ptp_write16(out + {position}, {field});" for position in positions)
    return "\n".join(code + ["}", "#endif", ""])


def install(source: Path, replace: bool = False) -> None:
    """Copy the device sources and add the Meson registration idempotently."""
    usb = source / "hw" / "usb"
    if (source / "VERSION").read_text().strip() != "11.1.3":
        raise RuntimeError("This device port targets QEMU 11.1.3")
    meson = usb / "meson.build"
    current = meson.read_text()
    if current.count(ANCHOR) != 1:
        raise RuntimeError("Unexpected QEMU USB Meson layout")
    updates = {usb / name: (ROOT / "qemu" / "ptp" / name).read_text()
               for name in ("dev-ptp.c", "ptp-protocol.h")}
    updates[usb / "ptp-descriptor.h"] = descriptor_header()
    for path, content in updates.items():
        if path.exists() and path.read_text() != content and not replace:
            raise RuntimeError(f"Refusing to overwrite {path}; inspect or use --replace")
    for path, content in updates.items():
        path.write_text(content)
    if ADDITION not in current:
        meson.write_text(current.replace(ANCHOR, ANCHOR + "\n" + ADDITION))
    print(f"Installed usb-ptp sources in {usb}; build QEMU normally.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("qemu_source", type=Path)
    parser.add_argument("--replace", action="store_true")
    args = parser.parse_args()
    install(args.qemu_source.resolve(), args.replace)
