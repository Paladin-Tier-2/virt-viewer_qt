#!/usr/bin/env python3
"""Experimental USB Precision Touchpad via usbredir; no Qt or QEMU patch required.

Protocol: https://sources.debian.org/src/usbredir/0.8.0-1/usb-redirection-protocol.txt
HID: https://learn.microsoft.com/en-us/windows-hardware/design/component-guidelines/touchpad-windows-precision-touchpad-collection
Local testing only; the temporary VID/PID is not a production assignment.
"""
import argparse
import socket
import select
import struct
import sys
import time

USB_REDIR_HELLO = 0
USB_REDIR_DEVICE_CONNECT = 1
USB_REDIR_DEVICE_DISCONNECT = 2
USB_REDIR_RESET = 3
USB_REDIR_INTERFACE_INFO = 4
USB_REDIR_EP_INFO = 5
USB_REDIR_SET_CONFIGURATION = 6
USB_REDIR_GET_CONFIGURATION = 7
USB_REDIR_CONFIGURATION_STATUS = 8
USB_REDIR_SET_ALT_SETTING = 9
USB_REDIR_GET_ALT_SETTING = 10
USB_REDIR_ALT_SETTING_STATUS = 11
USB_REDIR_START_INTERRUPT_RECEIVING = 15
USB_REDIR_STOP_INTERRUPT_RECEIVING = 16
USB_REDIR_INTERRUPT_RECEIVING_STATUS = 17
USB_REDIR_CANCEL_DATA_PACKET = 21
USB_REDIR_DEVICE_DISCONNECT_ACK = 24
USB_REDIR_CONTROL_PACKET = 100
USB_REDIR_INTERRUPT_PACKET = 103

CAP_CONNECT_DEVICE_VERSION = 1 << 1
CAP_DEVICE_DISCONNECT_ACK = 1 << 3
CAP_EP_INFO_MAX_PACKET_SIZE = 1 << 4
CAP_64BITS_IDS = 1 << 5
CAP_32BITS_BULK_LENGTH = 1 << 6

EP_TYPE_CONTROL = 0
EP_TYPE_INTERRUPT = 3
EP_TYPE_INVALID = 255


def build_hid_report_descriptor(width_tenths: int, height_tenths: int, max_x: int, max_y: int) -> bytes:
    d = bytearray()

    def emit(*bs: int) -> None:
        d.extend(bs)

    def u16(v: int) -> tuple[int, int]:
        return (v & 0xFF, (v >> 8) & 0xFF)

    def finger() -> None:
        emit(0x05, 0x0D, 0x09, 0x22, 0xA1, 0x02)
        emit(0x55, 0x00, 0x65, 0x00, 0x35, 0x00, 0x45, 0x00)
        emit(0x09, 0x47, 0x09, 0x42, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x02, 0x81, 0x02)
        emit(0x09, 0x51, 0x25, 0x0F, 0x75, 0x04, 0x95, 0x01, 0x81, 0x02)
        emit(0x75, 0x02, 0x95, 0x01, 0x81, 0x03)
        emit(0x05, 0x01, 0x09, 0x30, 0x15, 0x00, 0x26, *u16(max_x))
        emit(0x55, 0x0E, 0x65, 0x11, 0x35, 0x00, 0x46, *u16(width_tenths))
        emit(0x75, 0x10, 0x95, 0x01, 0x81, 0x02)
        emit(0x09, 0x31, 0x26, *u16(max_y), 0x46, *u16(height_tenths), 0x81, 0x02)
        emit(0xC0)

    emit(0x05, 0x0D, 0x09, 0x05, 0xA1, 0x01, 0x85, 0x01)
    for _ in range(5):
        finger()

    # 32-bit unsigned 65535 avoids 16-bit signed -1 interpretation in HID parsers.
    emit(0x05, 0x0D, 0x55, 0x0C, 0x66, 0x01, 0x10)
    emit(0x47, 0xFF, 0xFF, 0x00, 0x00, 0x27, 0xFF, 0xFF, 0x00, 0x00)
    emit(0x35, 0x00, 0x15, 0x00, 0x09, 0x56, 0x75, 0x10, 0x95, 0x01, 0x81, 0x02)
    emit(0x55, 0x00, 0x65, 0x00, 0x35, 0x00, 0x45, 0x00)
    emit(0x09, 0x54, 0x15, 0x00, 0x25, 0x05, 0x75, 0x08, 0x95, 0x01, 0x81, 0x02)
    emit(0x05, 0x09, 0x09, 0x01, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x01, 0x81, 0x02)
    emit(0x75, 0x07, 0x95, 0x01, 0x81, 0x03)

    emit(0x05, 0x0D, 0x85, 0x02, 0x09, 0x55, 0x09, 0x59, 0x15, 0x00, 0x25, 0x0F)
    emit(0x75, 0x04, 0x95, 0x02, 0xB1, 0x02)
    emit(0x06, 0x00, 0xFF, 0x85, 0x03, 0x09, 0xC5, 0x15, 0x00, 0x26, 0xFF, 0x00)
    emit(0x75, 0x08, 0x96, 0x00, 0x01, 0xB1, 0x02, 0xC0)

    emit(0x05, 0x0D, 0x09, 0x0E, 0xA1, 0x01)
    emit(0x85, 0x04, 0x09, 0x22, 0xA1, 0x02, 0x09, 0x52, 0x15, 0x00, 0x25, 0x0A)
    emit(0x75, 0x08, 0x95, 0x01, 0xB1, 0x02, 0xC0)
    emit(0x85, 0x05, 0x09, 0x23, 0xA1, 0x02, 0x09, 0x57, 0x09, 0x58)
    emit(0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x02, 0xB1, 0x02)
    emit(0x75, 0x06, 0x95, 0x01, 0xB1, 0x03, 0xC0)
    emit(0x85, 0x06, 0x09, 0x23, 0xA1, 0x02, 0x09, 0x60)
    emit(0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x01, 0xB1, 0x02)
    emit(0x75, 0x07, 0x95, 0x01, 0xB1, 0x03, 0xC0, 0xC0)

    emit(0x05, 0x01, 0x09, 0x02, 0xA1, 0x01, 0x85, 0x07, 0x09, 0x01, 0xA1, 0x00)
    emit(0x05, 0x09, 0x19, 0x01, 0x29, 0x02, 0x15, 0x00, 0x25, 0x01)
    emit(0x75, 0x01, 0x95, 0x02, 0x81, 0x02, 0x75, 0x06, 0x95, 0x01, 0x81, 0x03)
    emit(0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x15, 0x81, 0x25, 0x7F)
    emit(0x75, 0x08, 0x95, 0x02, 0x81, 0x06, 0xC0, 0xC0)
    return bytes(d)


def usb_str_desc(text: str) -> bytes:
    enc = text.encode("utf-16le")
    return bytes([len(enc) + 2, 0x03]) + enc


def load_hqa_blob(path: str | None) -> bytes:
    if path:
        raw = open(path, "rb").read()
        if len(raw) == 256:
            return raw
        text = raw.decode("ascii").replace(",", " ").replace("0x", " ").replace("0X", " ")
        parsed = bytes(int(tok, 16) for tok in text.split())
        if len(parsed) != 256:
            raise ValueError(f"Expected 256 bytes in {path}, got {len(parsed)}")
        return parsed
    print("Using unsigned 256-byte certification-status report (Windows 10 PoC).")
    return bytes(256)


class UsbRedirPtpDevice:
    def __init__(self, host: str, port: int, width_mm: float, height_mm: float, pad_type: int, hqa_blob: bytes):
        self.width_mm = width_mm
        self.height_mm = height_mm
        self.max_x = int(round(width_mm * 20.0))
        self.max_y = int(round(height_mm * 20.0))
        self.pad_type = pad_type & 0x0F
        self.hqa_blob = hqa_blob
        self.hid_report_desc = build_hid_report_descriptor(
            int(round(width_mm * 10.0)), int(round(height_mm * 10.0)), self.max_x, self.max_y
        )
        self.hid_desc = struct.pack("<BBHBBBH", 9, 0x21, 0x0111, 0x00, 1, 0x22, len(self.hid_report_desc))
        self.device_desc = struct.pack("<BBHBBBBHHHBBBB", 18, 1, 0x0200, 0, 0, 0, 64, 0x0627, 0xF001, 0x0100, 1, 2, 3, 1)
        cfg_total = 9 + 9 + 9 + 7
        self.config_desc = (
            struct.pack("<BBHBBBBB", 9, 2, cfg_total, 1, 1, 0, 0x80, 50)
            + struct.pack("<BBBBBBBBB", 9, 4, 0, 0, 1, 0x03, 0x00, 0x00, 0)
            + self.hid_desc
            + struct.pack("<BBBBHB", 7, 5, 0x81, 0x03, 64, 4)
        )
        self.strings = {
            0: b"\x04\x03\x09\x04",
            1: usb_str_desc("VQT experimental"),
            2: usb_str_desc("VQT USB Precision Touchpad PoC"),
            3: usb_str_desc("PTP-POC-0001"),
        }
        self.config = 0
        self.input_mode = 0
        self.surface_switch = 1
        self.button_switch = 1
        self.latency_mode = 0
        self.idle = 0
        self.intr_active = False
        self.next_intr_id = 0
        self.last_scan_time = 0
        self.last_report = bytes([0x01]) + bytes(29)

        self.rx = bytearray()
        self.wide_ids = False
        self.sock = socket.create_connection((host, port), timeout=5)
        self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self._handshake()

    def _send_pkt(self, ptype: int, pid: int, body: bytes = b"") -> None:
        """Send a framed usbredir message using the negotiated ID width."""
        fmt = "<IIQ" if self.wide_ids else "<III"
        self.sock.sendall(struct.pack(fmt, ptype, len(body), pid) + body)

    def _recv_pkt(self) -> tuple[int, int, bytes]:
        """Read one packet; retain partial headers and bodies across timeouts."""
        fmt = "<IIQ" if self.wide_ids else "<III"
        size = struct.calcsize(fmt)
        while True:
            if len(self.rx) >= size:
                ptype, length, pid = struct.unpack_from(fmt, self.rx)
                if length > 1024 * 1024:
                    raise RuntimeError(f"Unexpected packet length: {length}")
                if len(self.rx) >= size + length:
                    body = bytes(self.rx[size:size + length])
                    del self.rx[:size + length]
                    return ptype, pid, body
            chunk = self.sock.recv(65536)
            if not chunk:
                raise EOFError("QEMU usbredir socket closed")
            self.rx.extend(chunk)

    def _handshake(self) -> None:
        caps = (
            CAP_CONNECT_DEVICE_VERSION
            | CAP_DEVICE_DISCONNECT_ACK
            | CAP_EP_INFO_MAX_PACKET_SIZE
            | CAP_64BITS_IDS
            | CAP_32BITS_BULK_LENGTH
        )
        hello = b"ptp-poc-0.7".ljust(64, b"\x00") + struct.pack("<I", caps)
        self._send_pkt(USB_REDIR_HELLO, 0, hello)
        ptype, _, body = self._recv_pkt()
        if ptype != USB_REDIR_HELLO or len(body) < 68:
            raise RuntimeError(f"Invalid HELLO: type={ptype}, length={len(body)}")
        peer_caps, = struct.unpack_from("<I", body, 64)
        required = CAP_CONNECT_DEVICE_VERSION | CAP_EP_INFO_MAX_PACKET_SIZE | CAP_64BITS_IDS | CAP_32BITS_BULK_LENGTH
        if peer_caps & required != required:
            raise RuntimeError(f"Missing required QEMU capabilities: 0x{peer_caps:08x}")
        self.wide_ids = True
        print("[usbredir] QEMU hello:", body[:64].split(b"\x00", 1)[0].decode(errors="replace"))

        self._announce_interfaces()
        dev_conn = struct.pack("<BBBBHHH", 1, 0, 0, 0, 0x0627, 0xF001, 0x0100)
        self._send_pkt(USB_REDIR_DEVICE_CONNECT, 0, dev_conn)

    def _announce_interfaces(self) -> None:
        """Announce the single HID interface and its interrupt endpoint."""
        # ep_info: 32 endpoints (0..15 OUT, 16..31 IN). EP0=0, EP0x81=17.
        ep_types = [EP_TYPE_INVALID] * 32
        intervals = [0] * 32
        ifaces = [0] * 32
        max_pkts = [0] * 32
        ep_types[0] = EP_TYPE_CONTROL
        ep_types[16] = EP_TYPE_CONTROL
        max_pkts[0] = 64
        max_pkts[16] = 64
        ep_types[17] = EP_TYPE_INTERRUPT
        intervals[17] = 4
        max_pkts[17] = 64
        ep_info = bytes(ep_types) + bytes(intervals) + bytes(ifaces) + struct.pack("<32H", *max_pkts)
        self._send_pkt(USB_REDIR_EP_INFO, 0, ep_info)

        iface_info = struct.pack("<I32B32B32B32B", 1, *([0] + [0] * 31), *([0x03] + [0] * 31), *([0] * 32), *([0] * 32))
        self._send_pkt(USB_REDIR_INTERFACE_INFO, 0, iface_info)

    def _handle_control(self, pid: int, body: bytes) -> None:
        ep, req, req_type, _status, val, idx, length = struct.unpack("<BBBBHHH", body[:10])
        out_data = body[10:]
        resp = b""
        status = 0
        print(f"[EP0] type={req_type:02x} req={req:02x} value={val:04x} index={idx} length={length}", flush=True)

        if req_type == 0x80 and req == 0x06:
            dtype, dindex = val >> 8, val & 0xFF
            if dtype == 1:
                resp = self.device_desc
            elif dtype == 2:
                resp = self.config_desc
            elif dtype == 3 and dindex in self.strings:
                resp = self.strings[dindex]
            else:
                status = 4
        elif req_type == 0x81 and req == 0x06:
            dtype = val >> 8
            if dtype == 0x22:
                resp = self.hid_report_desc
                print(f"[EP0] GET_DESCRIPTOR Report ({len(resp)} B)")
            elif dtype == 0x21:
                resp = self.hid_desc
            else:
                status = 4
        elif req_type == 0xA1 and req == 0x01:
            rtype, rid = val >> 8, val & 0xFF
            if rtype == 3 and rid == 2:
                resp = bytes([0x02, (self.pad_type << 4) | 0x05])
                print(f"[EP0] GET_REPORT Feature ID=2 -> 0x{resp[1]:02X}")
            elif rtype == 3 and rid == 3:
                resp = bytes([0x03]) + self.hqa_blob
                print(f"[EP0] GET_REPORT Feature ID=3 PTPHQA ({len(resp)} B)")
            elif rtype == 3 and rid == 4:
                resp = bytes([0x04, self.input_mode])
            elif rtype == 3 and rid == 5:
                resp = bytes([0x05, (self.button_switch << 1) | self.surface_switch])
            elif rtype == 3 and rid == 6:
                resp = bytes([0x06, self.latency_mode])
            elif rtype == 1 and rid == 1:
                resp = self.last_report
            else:
                status = 4
        elif req_type == 0x21 and req == 0x09:
            rtype, rid = val >> 8, val & 0xFF
            payload_val = out_data[1] if len(out_data) >= 2 else (out_data[0] if out_data else 0)
            if rtype == 3 and rid == 4:
                self.input_mode = 3 if payload_val == 3 else 0
                print(f"[EP0] SET_REPORT Feature ID=4 InputMode={self.input_mode} (raw={payload_val})")
            elif rtype == 3 and rid == 5:
                self.surface_switch = payload_val & 1
                self.button_switch = (payload_val >> 1) & 1
                print(f"[EP0] SET_REPORT Feature ID=5 Surface={self.surface_switch} Button={self.button_switch}")
            elif rtype == 3 and rid == 6:
                self.latency_mode = payload_val & 1
                print(f"[EP0] SET_REPORT Feature ID=6 Latency={self.latency_mode}")
            else:
                status = 4
        elif req_type == 0x21 and req == 0x0A:
            self.idle = val >> 8
        elif req_type == 0xA1 and req == 0x02:
            resp = bytes([self.idle])
        elif req == 0 and req_type in (0x80, 0x81, 0x82):  # GET_STATUS
            resp = bytes(2)
        elif req_type == 0x80 and req == 8:  # GET_CONFIGURATION
            resp = bytes([self.config])
        elif req_type == 0x81 and req == 10:  # GET_INTERFACE
            resp = b"\x00"
        elif req_type == 0x02 and req == 1 and val == 0:  # CLEAR_FEATURE(ENDPOINT_HALT)
            pass
        elif req_type == 0x00 and req == 0x09:
            self.config = val & 0xFF
        else:
            status = 4

        resp = resp[:length]
        actual = len(resp) if req_type & 0x80 else (len(out_data) if status == 0 else 0)
        reply_hdr = struct.pack("<BBBBHHH", ep, req, req_type, status, val, idx, actual)
        self._send_pkt(USB_REDIR_CONTROL_PACKET, pid, reply_hdr + (resp if req_type & 0x80 else b""))

    def pump(self, duration_s: float) -> None:
        end = time.monotonic() + duration_s
        while time.monotonic() < end:
            self.sock.settimeout(max(0.002, end - time.monotonic()))
            try:
                ptype, pid, body = self._recv_pkt()
            except TimeoutError:
                break
            if ptype == USB_REDIR_RESET:
                self.config = 0
                self.intr_active = False
                self.idle = 0
                self.last_report = bytes([1]) + bytes(29)
                self.input_mode = 0
                self.surface_switch = 1
                self.button_switch = 1
                self.latency_mode = 0
                print("[usbredir] USB RESET")
            elif ptype == USB_REDIR_SET_CONFIGURATION:
                self.config = body[0]
                self.intr_active = False
                self._announce_interfaces()
                self._send_pkt(USB_REDIR_CONFIGURATION_STATUS, pid, struct.pack("<BB", 0, self.config))
            elif ptype == USB_REDIR_GET_CONFIGURATION:
                self._send_pkt(USB_REDIR_CONFIGURATION_STATUS, pid, struct.pack("<BB", 0, self.config))
            elif ptype == USB_REDIR_SET_ALT_SETTING:
                iface, alt = struct.unpack("<BB", body[:2])
                self._announce_interfaces()
                self._send_pkt(USB_REDIR_ALT_SETTING_STATUS, pid, struct.pack("<BBB", 0, iface, alt))
            elif ptype == USB_REDIR_GET_ALT_SETTING:
                self._send_pkt(USB_REDIR_ALT_SETTING_STATUS, pid, struct.pack("<BBB", 0, body[0], 0))
            elif ptype == USB_REDIR_START_INTERRUPT_RECEIVING:
                ep = body[0]
                self.intr_active = ep == 0x81
                self.next_intr_id = 0
                self._send_pkt(USB_REDIR_INTERRUPT_RECEIVING_STATUS, pid, struct.pack("<BB", 0, ep))
                print(f"[usbredir] START_INTERRUPT_RECEIVING ep=0x{ep:02X}")
            elif ptype == USB_REDIR_STOP_INTERRUPT_RECEIVING:
                ep = body[0]
                self.intr_active = False
                self._send_pkt(USB_REDIR_INTERRUPT_RECEIVING_STATUS, pid, struct.pack("<BB", 0, ep))
            elif ptype == USB_REDIR_CONTROL_PACKET:
                self._handle_control(pid, body)
            elif ptype == USB_REDIR_CANCEL_DATA_PACKET:
                pass  # Control transfers are completed synchronously.
            else:
                print(f"[usbredir] Unhandled packet type={ptype} length={len(body)}")

    def send_ptp_frame(self, contacts: list[tuple[bool, bool, int, float, float]]) -> None:
        if not self.intr_active or self.input_mode != 3 or not self.surface_switch:
            raise RuntimeError("Not ready: need InputMode=3, enabled surface and interrupt reception")
        tick = (time.monotonic_ns() // 100_000) & 0xFFFF
        if tick == self.last_scan_time:
            tick = (self.last_scan_time + 1) & 0xFFFF
        self.last_scan_time = tick

        buf = bytearray(30)
        buf[0] = 0x01
        for i, (conf, tip, cid, x_mm, y_mm) in enumerate(contacts[:5]):
            x = max(0, min(self.max_x, int(round(x_mm * 20.0))))
            y = max(0, min(self.max_y, int(round(y_mm * 20.0))))
            flags_id = (1 if conf else 0) | (2 if tip else 0) | ((cid & 0x0F) << 2)
            struct.pack_into("<BHH", buf, 1 + i * 5, flags_id, x, y)
        struct.pack_into("<HBB", buf, 26, tick, len(contacts[:5]), 0)
        self.last_report = bytes(buf)

        pkt_hdr = struct.pack("<BBH", 0x81, 0, len(buf))
        self._send_pkt(USB_REDIR_INTERRUPT_PACKET, self.next_intr_id, pkt_hdr + buf)
        self.next_intr_id += 1

    def run_sequence(self, name: str) -> None:
        """Send deterministic gestures, independent of any physical touchpad."""
        if name != "idle-30s" and not (self.intr_active and self.input_mode == 3 and self.surface_switch):
            print(f"Not ready: mode={self.input_mode}, surface={self.surface_switch}, interrupt={self.intr_active}")
            return
        cx, cy = self.width_mm / 2.0, self.height_mm / 2.0
        if name == "pan-diag":
            steps = 50
            for i in range(steps + 1):
                t = i / steps
                x, y = cx - 12.5 + 25.0 * t, cy + 12.5 - 25.0 * t
                self.send_ptp_frame([(True, True, 0, x - 12.0, y), (True, True, 1, x + 12.0, y)])
                self.pump(0.008)
            self.send_ptp_frame([(True, False, 0, cx + 12.5 - 12.0, cy - 12.5), (True, False, 1, cx + 12.5 + 12.0, cy - 12.5)])
        elif name in ("pinch-in", "pinch-out"):
            r0, r1 = (15.0, 35.0) if name == "pinch-out" else (35.0, 15.0)
            steps = 60
            for i in range(steps + 1):
                r = r0 + (r1 - r0) * (i / steps)
                self.send_ptp_frame([(True, True, 2, cx - r, cy), (True, True, 3, cx + r, cy)])
                self.pump(0.008)
            self.send_ptp_frame([(True, False, 2, cx - r1, cy), (True, False, 3, cx + r1, cy)])
        elif name == "cancel-short":
            self.send_ptp_frame([(True, True, 4, cx - 12.0, cy), (True, True, 5, cx + 12.0, cy)])
            self.pump(0.025)
            self.send_ptp_frame([(True, True, 4, cx - 11.5, cy), (True, True, 5, cx + 12.5, cy)])
            self.pump(0.025)
            self.send_ptp_frame([(False, True, 4, cx - 11.5, cy), (False, True, 5, cx + 12.5, cy)])
            self.pump(0.008)
            self.send_ptp_frame([(False, False, 4, cx - 11.5, cy), (False, False, 5, cx + 12.5, cy)])
        elif name == "hold-lift":
            for i in range(30):
                y = cy - 0.5 * i
                self.send_ptp_frame([(True, True, 6, cx - 12.0, y), (True, True, 7, cx + 12.0, y)])
                self.pump(0.008)
            y_end = cy - 0.5 * 29
            self.pump(0.150)
            self.send_ptp_frame([(True, False, 6, cx - 12.0, y_end), (True, False, 7, cx + 12.0, y_end)])
        elif name == "idle-30s":
            self.pump(30.0)


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=47292)
    ap.add_argument("--size", choices=["120x75", "200x150"], default="120x75")
    ap.add_argument("--pad-type", type=int, choices=[0, 2], default=0)
    ap.add_argument("--delay", type=float, default=5.0, help="Seconds to focus the Windows app before each gesture")
    ap.add_argument("--hqa-file", default=None)
    ap.add_argument("--cmd", choices=["pan-diag", "pinch-in", "pinch-out", "cancel-short", "hold-lift", "idle-30s"], action="append")
    args = ap.parse_args()

    w, h = (120.0, 75.0) if args.size == "120x75" else (200.0, 150.0)
    dev = UsbRedirPtpDevice(args.host, args.port, w, h, args.pad_type, load_hqa_blob(args.hqa_file))
    commands = ("pan-diag", "pinch-in", "pinch-out", "cancel-short", "hold-lift", "idle-30s")
    try:
        print("Waiting for Windows enumeration; check Settings > Devices > Touchpad.", flush=True)
        deadline = time.monotonic() + 30
        while time.monotonic() < deadline and not (dev.intr_active and dev.input_mode == 3):
            dev.pump(0.25)
        print(f"State: mode={dev.input_mode}, interrupt={dev.intr_active}, surface={dev.surface_switch}", flush=True)
        for cmd in args.cmd or []:
            print(f"Running {cmd} in {args.delay:g}s; focus the guest app.", flush=True)
            dev.pump(args.delay)
            dev.run_sequence(cmd)
            dev.pump(0.5)
        print("Commands: " + ", ".join(commands) + ", status, quit", flush=True)
        while True:
            dev.pump(0.1)
            if not select.select([sys.stdin], [], [], 0)[0]:
                continue
            line = sys.stdin.readline()
            if not line or line.strip() == "quit":
                break
            cmd = line.strip()
            if cmd == "status":
                print(f"mode={dev.input_mode}, interrupt={dev.intr_active}, surface={dev.surface_switch}", flush=True)
            elif cmd in commands:
                print(f"Running {cmd} in {args.delay:g}s; focus the guest app.", flush=True)
                dev.pump(args.delay)
                dev.run_sequence(cmd)
                print("Done. Enter another command.", flush=True)
            else:
                print("Unknown command. Choose: " + ", ".join(commands), flush=True)
    except KeyboardInterrupt:
        pass
    finally:
        dev.sock.close()


if __name__ == "__main__":
    main()
