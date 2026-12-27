"""Exercise the local QEMU switch without touching a libvirt domain."""

import importlib.util
import os
import shutil
import stat
import subprocess
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

script = Path(__file__).resolve().parents[1] / "scripts/deploy-qemu.py"
spec = importlib.util.spec_from_file_location("deploy_qemu", script)
tool = importlib.util.module_from_spec(spec)
spec.loader.exec_module(tool)


class QemuDeployment(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.target = Path(folder.name) / tool.BINARY
        self.backup = self.target.with_suffix(".previous")
        self.source = Path(folder.name) / "built"
        self.target.write_bytes(b"old")
        self.target.chmod(0o751)
        self.source.write_bytes(b"new")
        self.enterContext(patch.object(tool, "build", return_value=self.source))
        self.enterContext(
            patch.object(tool, "version", side_effect=lambda path: path.read_bytes())
        )

    def test_upgrade_noop_and_rollback(self):
        with self.target.open("rb") as running:
            tool.update("deploy", self.target)
            self.assertEqual(running.read(), b"old")
        self.assertEqual(self.target.read_bytes(), b"new")
        self.assertEqual(stat.S_IMODE(self.target.stat().st_mode), 0o751)
        tool.update("deploy", self.target)
        self.assertEqual(self.backup.read_bytes(), b"old")
        tool.update("rollback", self.target)
        self.assertEqual(self.target.read_bytes(), b"old")
        self.assertFalse(self.backup.exists())

    @unittest.skipUnless(shutil.which("setfacl"), "setfacl unavailable")
    def test_preserves_named_user_access(self):
        subprocess.run(["setfacl", "-m", "u:12345:--x", self.target], check=True)
        acl = "system.posix_acl_access"
        expected = os.getxattr(self.target, acl)
        tool.update("deploy", self.target)
        self.assertEqual(os.getxattr(self.target, acl), expected)
        tool.update("rollback", self.target)
        self.assertEqual(os.getxattr(self.target, acl), expected)

    def test_bad_copy_preserves_both_files(self):
        self.backup.write_bytes(b"older")
        with (
            patch.object(
                shutil, "copyfile", side_effect=lambda _, dest: dest.write_bytes(b"bad")
            ),
            self.assertRaises(OSError),
        ):
            tool.update("deploy", self.target)
        self.assertEqual(self.target.read_bytes(), b"old")
        self.assertEqual(self.backup.read_bytes(), b"older")

    def test_refuses_linked_backup(self):
        self.backup.symlink_to(self.source)
        with self.assertRaises(ValueError):
            tool.update("rollback", self.target)
        self.assertEqual(self.target.read_bytes(), b"old")
