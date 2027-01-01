"""Regression cases for scroll stage attribution."""

from contextlib import redirect_stdout
from io import StringIO
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from scroll_trace import analyze


def summary(data):
    out = StringIO()
    with redirect_stdout(out):
        analyze(data.splitlines())
    return out.getvalue()


class ScrollTrace(unittest.TestCase):
    def test_delivery_vs_presentation(self):
        trace = """vqt-frame 1000 0 wheel 10 1
vqt-frame 2000 1 arrival 0 0
vqt-frame 3000 1 swapped 0 0
vqt-frame 9000 0 wheel 18 1
vqt-frame 10000 2 arrival 0 0
vqt-frame 11000 2 swapped 0 0
vqt-frame 17000 0 wheel 26 1
vqt-frame 29000 1 presented 12000 4166
vqt-frame 30000 2 presented 24500 4166
vqt-frame 301000 0 wheel 310 1
vqt-frame 302000 3 arrival 0 0
vqt-frame 309000 0 wheel 318 1
vqt-frame 310000 3 presented 310000 4166
vqt-frame 317000 0 wheel 326 1"""
        result = summary(trace)
        self.assertRegex(result, r"Qt wheel delivery\s+4\s+8.00")
        self.assertRegex(result, r"Wayland presentations\s+1\s+12.50")
        self.assertIn("2     8.00     8.00    12.50    +4.50", result)

    def test_native_pan_without_wheel(self):
        trace = """vqt-frame 1000 0 contact 0 0
vqt-frame 1200 0 received 44 3
vqt-frame 2000 1 arrival 0 0
vqt-frame 2001 1 present 44 3
vqt-frame 2500 1 compose 0 0
vqt-frame 3000 1 swapped 0 0
vqt-frame 5000 0 contact 0 0
vqt-frame 6000 2 arrival 0 0
vqt-frame 9000 0 contact 0 0
vqt-frame 10000 1 presented 4000 4166
vqt-frame 14000 2 presented 12333 4166
vqt-frame 15000 0 keepalive 0 0"""
        result = summary(trace)
        self.assertRegex(result, r"received to arrival\s+1\s+0.80")
        self.assertRegex(result, r"PTP contact writes\s+2\s+4.00")
        self.assertRegex(result, r"compose to swapped\s+1\s+0.50")
        self.assertRegex(result, r"Wayland presentations\s+1\s+8.33")
        self.assertNotIn("PTP mm", result)

    def test_motion_and_holds_during_source_gaps(self):
        trace = """vqt-frame 1000 0 contact 0 0
vqt-frame 2000 1 arrival 0 0
vqt-frame 3000 0 evdev-sync 1000 1
vqt-frame 4000 0 evdev-sync 250 1
vqt-frame 5000 0 contact 0 0
vqt-frame 6000 2 arrival 0 0
vqt-frame 7000 0 evdev-sync 0 1
vqt-frame 8000 3 arrival 0 0
vqt-frame 9000 0 contact 0 0
vqt-frame 10000 1 presented 4000 4166
vqt-frame 14000 2 presented 12333 4166
vqt-frame 18000 3 presented 16500 4166"""
        result = summary(trace)
        self.assertIn("PTP mm", result)
        self.assertRegex(result, r"2\s+4.00\s+-\s+8.33\s+\+4.33\s+1.25")
        self.assertRegex(result, r"3\s+2.00\s+-\s+4.17\s+\+2.17\s+0.00")

    def test_no_timing(self):
        result = summary("\n".join(f"vqt-frame {i} 0 wheel 0 1" for i in range(3)))
        self.assertIn("No comparable monotonic presentation timestamps", result)
        self.assertIn("No wheel events", summary(""))


if __name__ == "__main__":
    unittest.main()
