"""Compile the portable native-device protocol core and compare its HID bytes."""
import subprocess
import tempfile
import unittest
from pathlib import Path

from install_qemu_ptp import descriptor_header, ROOT
from poc_usbredir_ptp import build_hid_report_descriptor


class NativePtpTest(unittest.TestCase):
    def test_c_protocol_and_descriptor(self):
        with tempfile.TemporaryDirectory() as directory:
            work = Path(directory)
            (work / "ptp-descriptor.h").write_text(descriptor_header())
            (work / "test.c").write_text(r'''
#include <assert.h>
#include <stdio.h>
#include "ptp-protocol.h"
#include "ptp-descriptor.h"

int main(void)
{
    uint8_t frame[36] = {'P','T','P','1',1,2,0,1};
    uint8_t report[30], cancel[30], geometry[12], desc[640];
    assert(ptp_geometry_valid(400, 300, 20));
    assert(!ptp_geometry_valid(400, 300, 100));
    assert(!ptp_geometry_valid(0xffffffffu, 300, 20));
    ptp_config(geometry, 400, 300, 20);
    assert(!memcmp(geometry, "PTPC\1\0", 6));
    assert(ptp_read16(geometry+6) == 400 && ptp_read16(geometry+10) == 20);
    frame[10] = 3;
    frame[15] = 7;
    ptp_write16(frame+11, 4000);
    ptp_write16(frame+13, 3000);
    ptp_write16(frame+16, 4240);
    ptp_write16(frame+18, 3000);
    assert(ptp_decode(frame, 8000, 6000, report));
    assert(report[0] == 1 && report[28] == 2 && ptp_has_contacts(report));
    assert(!memcmp(report+1, frame+10, 10));
    assert(ptp_cancel_report(report, cancel, true));
    assert(cancel[1] == 2 && cancel[6] == 6);
    assert(ptp_cancel_report(report, cancel, false));
    assert(cancel[1] == 0 && cancel[6] == 4 && !ptp_has_contacts(cancel));
    frame[15] = 3;
    assert(!ptp_decode(frame, 8000, 6000, report));
    frame[15] = 7;
    frame[20] = 1;
    assert(!ptp_decode(frame, 8000, 6000, report));
    frame[20] = 0;
    ptp_write16(frame+11, 8001);
    assert(!ptp_decode(frame, 8000, 6000, report));
    ptp_make_descriptor(desc, 4000, 3000, 8000, 6000);
    assert(fwrite(desc, 1, sizeof(desc), stdout) == sizeof(desc));
    ptp_make_descriptor(desc, 5000, 3500, 10000, 7000);
    assert(fwrite(desc, 1, sizeof(desc), stdout) == sizeof(desc));
    return 0;
}
''')
            binary = work / "test"
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-I", str(ROOT / "qemu" / "ptp"), "-I", str(work),
                            str(work / "test.c"), "-o", str(binary)], check=True)
            data = subprocess.check_output([str(binary)])
            self.assertEqual(data, build_hid_report_descriptor(4000, 3000, 8000, 6000)
                             + build_hid_report_descriptor(5000, 3500, 10000, 7000))


if __name__ == "__main__":
    unittest.main()
