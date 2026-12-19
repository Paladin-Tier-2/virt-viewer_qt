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

    def test_no_timing(self):
        result = summary("\n".join(f"vqt-frame {i} 0 wheel 0 1" for i in range(3)))
        self.assertIn("No comparable monotonic presentation timestamps", result)
        self.assertIn("No wheel events", summary(""))


if __name__ == "__main__":
    unittest.main()
