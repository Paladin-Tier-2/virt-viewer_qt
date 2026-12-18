"""Check native PTP XML device ordering and explicit USB bus selection."""
import json
import tempfile
import unittest
from pathlib import Path
import xml.etree.ElementTree as ET

from prepare_native_ptp_xml import prepare, QEMU


class PrepareNativePtpTest(unittest.TestCase):
    def generate(self, controller):
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / "vm.xml"
            source.write_text(
                "<domain type='kvm'><devices><emulator>/old/qemu</emulator>"
                + controller + "</devices></domain>"
            )
            root = ET.fromstring(prepare(source, Path("/new/qemu"), 47293))
        args = [node.get("value") for node in root.findall(f"{{{QEMU}}}commandline/{{{QEMU}}}arg")]
        return json.loads(args[args.index("-device") + 1])

    def test_existing_controller(self):
        ptp = self.generate("<controller type='usb' index='0' model='qemu-xhci'/>")
        self.assertEqual(ptp["bus"], "usb.0")
        self.assertEqual(ptp["driver"], "usb-ptp")
        self.assertEqual(ptp["width-mm"], 400)

    def test_controller_alias(self):
        ptp = self.generate("<controller type='usb' index='2' model='qemu-xhci'>"
                            "<alias name='ua-custom-usb'/></controller>")
        self.assertEqual(ptp["bus"], "ua-custom-usb.0")

    def test_missing_controller(self):
        with self.assertRaisesRegex(ValueError, "xHCI"):
            self.generate("")


if __name__ == "__main__":
    unittest.main()
