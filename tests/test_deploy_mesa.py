"""Offline deployment tests. No libvirt import or Windows access required."""

import hashlib
import importlib.util
import io
import json
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path, PureWindowsPath
from unittest.mock import Mock, patch

SCRIPTS = Path(__file__).resolve().parents[1] / "scripts"
sys.path.insert(0, str(SCRIPTS))

import mesa_release

spec = importlib.util.spec_from_file_location("deploy", SCRIPTS / "deploy-mesa.py")
tool = importlib.util.module_from_spec(spec)
spec.loader.exec_module(tool)


def state(version, inf, dll):
    """Create a healthy guest snapshot with both applications using the x64 DLL."""
    return {
        "device": "gpu",
        "inf": inf,
        "error": 0,
        "boot": 1,
        "version": version,
        "hz": 240,
        "kernel": "kernel",
        "x64": dll,
        "x86": "wow",
        "modules": [
            {"name": name, "hash": dll, "path": r"C:\Windows\System32\viogpu_d3d10.dll"}
            for name in ("dwm", "ONENOTE")
        ],
    }


class Deployment(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.receipt = Path(temp.name) / "rollback.json"
        self.before = state("1.0.0.1", "oem1.inf", "old")
        self.after = state("1.0.0.2", "oem2.inf", "new")
        self.manifest = {
            "release": {"version": self.after["version"], "signer": "signer"},
            "sha256": {"archive": "zip", **{k: self.after[k] for k in tool.MEMBERS}},
        }
        self.guest = Mock()
        self.guest.call.side_effect = [None, "backup", "oem2.inf", None]
        self.enterContext(patch.object(tool, "check_viewer_closed"))
        self.enterContext(patch.object(tool.time, "sleep"))
        self.after["boot"] = 2

    def install(self, current):
        """Simulate a Windows upgrade, including the first probe after reboot."""
        return tool.deploy(
            self.guest, current, self.manifest, (b"zip", b"cert"), self.receipt
        )

    def test_matching_version_checks_every_binary(self):
        for key in tool.MEMBERS:
            with self.subTest(key=key), self.assertRaisesRegex(RuntimeError, key):
                self.install(dict(self.after, **{key: "stale"}))
        self.guest.call.assert_not_called()

    def test_running_module_must_match(self):
        self.after["modules"][1]["hash"] = "old"
        with self.assertRaisesRegex(RuntimeError, "ONENOTE"):
            self.install(self.after)

    def test_missing_onenote_incomplete(self):
        self.after["modules"].pop()
        self.assertEqual(self.install(self.after), 2)

    def test_verified_install_is_idempotent(self):
        self.assertEqual(self.install(self.after), 0)
        self.assertFalse(self.guest.mock_calls)

    def test_backup_failure_prevents_install(self):
        self.guest.call.side_effect = [None, RuntimeError("backup failed"), None]
        with self.assertRaisesRegex(RuntimeError, "backup failed"):
            self.install(self.before)
        self.assertEqual(
            [c.args[0] for c in self.guest.call.call_args_list],
            ["prepare", "backup", "cleanup"],
        )
        self.guest.reboot.assert_not_called()

    def test_install_failure_keeps_previous_receipt(self):
        self.receipt.write_text("original")
        self.guest.call.side_effect = [
            None,
            "backup",
            RuntimeError("install failed"),
            None,
        ]
        with self.assertRaisesRegex(RuntimeError, "install failed"):
            self.install(self.before)
        self.assertEqual(self.receipt.read_text(), "original")
        self.assertTrue(self.receipt.with_suffix(".pending.json").exists())
        self.guest.reboot.assert_not_called()

    def test_upgrade_and_guarded_rollback(self):
        self.guest.call.side_effect = [None, "backup", "oem2.inf", None, self.after]
        self.assertEqual(self.install(self.before), 0)
        record = json.loads(self.receipt.read_text())
        for key in ("version", "device", "inf", *tool.MEMBERS):
            self.assertEqual(record["previous"][key], self.before[key])
        old = Mock()
        old.call.side_effect = ["oem1.inf", dict(self.before, boot=3)]
        for key in ("device", "inf", "version"):
            wrong = dict(self.after, **{key: "unrelated"})
            with self.assertRaises(RuntimeError):
                tool.rollback(old, wrong, record)
        old.call.assert_not_called()
        self.assertEqual(tool.rollback(old, self.after, record), 0)
        old.reboot.assert_called_once()
        self.assertEqual(old.call.call_args_list[0].args, ("rollback",))

    def test_post_reboot_mismatch_fails(self):
        self.guest.call.side_effect = [
            None,
            "backup",
            "oem2.inf",
            None,
            dict(self.after, x86="stale"),
        ]
        with self.assertRaisesRegex(RuntimeError, "x86"):
            self.install(self.before)
        self.assertTrue(self.receipt.exists())

    def test_offline_command_never_connects(self):
        target = self.receipt.with_name("local.toml")
        target.write_text('artifacts = "."\nuuid = "' + "0" * 32 + '"')
        with patch.object(tool, "Guest") as guest, patch.object(tool, "check_package"):
            self.assertEqual(tool.main(["check", "--target", str(target)]), 0)
            guest.assert_not_called()

    def test_pending_upgrade_blocks_changes(self):
        target = self.receipt.with_name("local.toml")
        target.write_text(
            f'artifacts = "{target.parent}"\nuuid = "{tool.uuid.UUID(int=0)}"'
        )
        target.with_name(f"rollback-{tool.uuid.UUID(int=0)}.pending.json").touch()
        with patch.object(tool, "Guest") as guest:
            for action in ("deploy", "rollback"):
                with self.assertRaisesRegex(RuntimeError, "Unfinished"):
                    tool.main([action, "--target", str(target)])
            guest.assert_not_called()


class Release(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.folder = Path(temp.name)
        cert = b"certificate"
        (self.folder / "signer.cer").write_bytes(cert)
        archive = self.folder / "driver.zip"
        with zipfile.ZipFile(archive, "w") as package:
            package.writestr("viogpu3d.inf", "DriverVer = 01/01/2026,1.0.0.2")
            package.writestr("viogpu3d.cat", b"catalog")
            for key, name in tool.MEMBERS.items():
                package.writestr(str(PureWindowsPath(name)), key.encode())

        self.manifest = {
            "release": {
                **mesa_release.source_pins(),
                "version": "1.0.0.2",
                "archive": archive.name,
                "certificate": "signer.cer",
                "signer": hashlib.sha1(cert).hexdigest(),
            },
            "sha256": {
                "archive": hashlib.sha256(archive.read_bytes()).hexdigest(),
                "certificate": hashlib.sha256(cert).hexdigest(),
                **{k: hashlib.sha256(k.encode()).hexdigest() for k in tool.MEMBERS},
            },
        }

    def test_archive_round_trip_and_mismatches(self):
        archive, cert = tool.check_package(self.manifest, self.folder)
        self.assertEqual(archive, (self.folder / "driver.zip").read_bytes())
        self.assertEqual(cert, b"certificate")
        for fields in self.manifest.values():
            for key in fields:
                with (
                    self.subTest(key=key),
                    patch.dict(fields, {key: "wrong"}),
                    self.assertRaises((ValueError, FileNotFoundError)),
                ):
                    tool.check_package(self.manifest, self.folder)

    def test_swapped_dlls(self):
        image = (
            b"MZ"
            + bytes(58)
            + (64).to_bytes(4, "little")
            + b"PE\0\0"
            + (0x8664).to_bytes(2, "little")
        )
        mesa_release.check_architecture(image, "x64")
        with self.assertRaisesRegex(ValueError, "Wrong machine"):
            mesa_release.check_architecture(image, "x86")

    def test_duplicate_or_unsafe_paths(self):
        for name in (
            "../driver.sys",
            r"x64\..\driver.sys",
            "DRIVER.SYS",
            "C:/driver.sys",
        ):
            with zipfile.ZipFile(io.BytesIO(), "w") as package:
                package.writestr("driver.sys", b"")
                package.writestr(name, b"")
                with self.assertRaises(ValueError):
                    mesa_release.package_files(package)


if __name__ == "__main__":
    unittest.main()
