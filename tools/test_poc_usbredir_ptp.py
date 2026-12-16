#!/usr/bin/env python3
"""Offline wire and report smoke test against a scripted USB-redirection peer."""
import socket
import struct
import threading
import time
import unittest
from poc_usbredir_ptp import UsbRedirPtpDevice, build_hid_report_descriptor


def receive(sock, fmt):
    def exact(n):
        data = bytearray()
        while len(data) < n:
            part = sock.recv(n - len(data))
            if not part:
                raise EOFError('peer closed')
            data.extend(part)
        return bytes(data)
    kind, length, pid = struct.unpack(fmt, exact(struct.calcsize(fmt)))
    return kind, pid, exact(length)


def packet(kind, pid, body=b'', fmt='<IIQ'):
    return struct.pack(fmt, kind, len(body), pid) + body


class ProtocolTest(unittest.TestCase):
    def test_descriptor_sizes(self):
        for w, h in [(120, 75), (200, 75), (200, 150), (400, 75), (400, 300)]:
            d = build_hid_report_descriptor(w * 10, h * 10, w * 20, h * 20)
            bits = {}
            pos = size = count = rid = depth = 0
            while pos < len(d):
                prefix = d[pos]
                n = (0, 1, 2, 4)[prefix & 3]
                value = int.from_bytes(d[pos+1:pos+1+n], 'little')
                item = prefix & 0xfc
                if item == 0x74: size = value
                elif item == 0x94: count = value
                elif item == 0x84: rid = value
                elif item == 0xa0: depth += 1
                elif item == 0xc0: depth -= 1
                elif item in (0x80, 0xb0):
                    bits[item, rid] = bits.get((item, rid), 0) + size * count
                pos += 1+n
            self.assertEqual(depth, 0)
            self.assertEqual(bits, {(0x80,1):232, (0xb0,2):8, (0xb0,3):2048,
                                    (0xb0,4):8, (0xb0,5):8, (0xb0,6):8, (0x80,7):24})

    def test_wire(self):
        listener = socket.socket()
        listener.bind(('127.0.0.1', 0))
        listener.listen()
        port = listener.getsockname()[1]
        failures = []
        ready = threading.Event()
        def peer():
            try:
                with listener.accept()[0] as s:
                    s.settimeout(4)
                    kind, pid, body = receive(s, '<III')
                    self.assertEqual((kind, pid, len(body)), (0, 0, 68))
                    s.sendall(packet(0, 0, b'mock-qemu'.ljust(64,b'\0') + struct.pack('<I', 0x7a), '<III'))
                    for kind, length in [(5,160),(4,132),(1,10)]:
                        k, i, b = receive(s, '<IIQ')
                        self.assertEqual((k,i,len(b)),(kind,0,length))
                    s.sendall(packet(3,0)+packet(6,123,b'\1'))
                    for kind in (5,4,8):
                        k,i,b=receive(s,'<IIQ'); self.assertEqual(k,kind)
                    # Fragment a control request across a pump timeout.
                    req=packet(100,0x100000001,struct.pack('<BBBBHHH',0x80,6,0x81,0,0x2200,0,640))
                    s.sendall(req[:7]); time.sleep(.15); s.sendall(req[7:])
                    k,i,b=receive(s,'<IIQ'); self.assertEqual((k,i),(100,0x100000001)); self.assertEqual(len(b),650)
                    for rid,value in [(4,3),(5,3)]:
                        s.sendall(packet(100,rid,struct.pack('<BBBBHHH',0,9,0x21,0,0x300|rid,0,2)+bytes([rid,value])))
                        k,i,b=receive(s,'<IIQ'); self.assertEqual((k,i,len(b)),(100,rid,10)); self.assertEqual(struct.unpack_from('<H',b,8)[0],2)
                    s.sendall(packet(15,77,b'\x81'))
                    self.assertEqual(receive(s,'<IIQ'),(17,77,b'\0\x81'))
                    ready.set()
                    k,i,b=receive(s,'<IIQ'); self.assertEqual((k,i,len(b)),(103,0,34)); self.assertEqual(b[:5],b'\x81\0\x1e\0\1')
                    self.assertEqual(b[32],2)
            except BaseException as e:
                failures.append(e); ready.set()
        worker = threading.Thread(target=peer,daemon=True); worker.start()
        dev = None
        try:
            dev = UsbRedirPtpDevice('127.0.0.1',port,120,75,0,bytes(256))
            until=time.monotonic()+3
            while not ready.is_set() and time.monotonic()<until: dev.pump(.05)
            if failures: raise failures[0]
            self.assertTrue(ready.is_set())
            self.assertEqual(dev.input_mode,3)
            dev.send_ptp_frame([(True,True,0,48,37.5),(True,True,1,72,37.5)])
            worker.join(3)
            self.assertFalse(worker.is_alive())
            if failures: raise failures[0]
        finally:
            if dev: dev.sock.close()
            listener.close()


if __name__ == '__main__':
    unittest.main()
