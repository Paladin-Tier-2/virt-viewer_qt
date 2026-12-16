#!/usr/bin/env python3
"""Regression tests for the local PTP1-to-HID relay boundary."""
import struct
import unittest
from live_ptp_relay import decode_contacts, cancel_contacts


def sample_frame():
    frame = bytearray(36)
    frame[:5] = b"PTP1\x01"
    frame[5] = 2
    frame[7] = 1
    struct.pack_into("<BHH", frame, 10, 3 | (4 << 2), 960, 750)
    struct.pack_into("<BHH", frame, 15, 3 | (5 << 2), 1440, 750)
    return frame


class RelayTest(unittest.TestCase):
    def test_decodes_two_contacts(self):
        self.assertEqual(decode_contacts(sample_frame()),
                         [(True, True, 4, 48, 37.5), (True, True, 5, 72, 37.5)])

    def test_wide_x_range(self):
        frame = sample_frame()
        struct.pack_into("<H", frame, 11, 8000)
        self.assertEqual(decode_contacts(frame)[0][3], 400.0)
        struct.pack_into("<H", frame, 11, 8001)
        with self.assertRaises(ValueError):
            decode_contacts(frame)

    def test_tall_y_range(self):
        frame = sample_frame()
        struct.pack_into("<H", frame, 13, 6000)
        self.assertEqual(decode_contacts(frame)[0][4], 300.0)
        struct.pack_into("<H", frame, 13, 6001)
        with self.assertRaises(ValueError):
            decode_contacts(frame)

    def test_rejects_bad_frames(self):
        for offset, value in [(0, 0), (5, 6), (6, 1), (7, 2), (10, 0x80),
                              (15, 3 | (4 << 2)), (20, 1), (35, 1)]:
            frame = sample_frame()
            frame[offset] = value
            with self.subTest(offset=offset), self.assertRaises(ValueError):
                decode_contacts(frame)
        with self.assertRaises(ValueError):
            decode_contacts(sample_frame()[:-1])

    def test_cancel_reports(self):
        class FakeDevice:
            intr_active = True
            input_mode = 3
            surface_switch = True
            frames = []

            def send_ptp_frame(self, frame):
                self.frames.append(frame)

            def pump(self, duration):
                pass

        device = FakeDevice()
        cancel_contacts(device, decode_contacts(sample_frame()))
        self.assertEqual(len(device.frames), 2)
        self.assertTrue(all(not c[0] and c[1] for c in device.frames[0]))
        self.assertTrue(all(not c[0] and not c[1] for c in device.frames[1]))
        self.assertEqual([c[2:] for c in device.frames[0]], [c[2:] for c in device.frames[1]])


if __name__ == "__main__":
    unittest.main()
