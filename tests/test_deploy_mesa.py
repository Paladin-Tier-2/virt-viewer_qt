"""Offline deployment tests. No libvirt import or Windows access required."""

import hashlib
import importlib.util
import io
import json
import subprocess
import sys
import tempfile
import tomllib
import unittest
import zipfile
from pathlib import Path, PureWindowsPath
from unittest.mock import Mock, patch

SCRIPTS = Path(__file__).resolve().parents[1] / "scripts"
sys.path.insert(0, str(SCRIPTS))

from graphics import mesa_release
from graphics.guest_agent import Guest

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


class DeploymentPaths(unittest.TestCase):
    def test_release_import_without_package(self):
        # Exercise the standalone build's imports without starting a driver build.
        subprocess.run(
            [sys.executable, "-B", "-c", "import mesa_release"],
            cwd=SCRIPTS / "graphics",
            check=True,
        )

    def test_windows_helpers(self):
        self.assertEqual(mesa_release.ROOT, SCRIPTS.parent)
        self.assertTrue(tool.GUEST_SCRIPT.is_file())
        with patch.object(mesa_release, "Guest") as guest:
            with mesa_release.signing_guest({}):
                self.assertTrue(guest.call_args.args[1].is_file())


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
        self.guest.call.side_effect = [None, "backup", None, None, self.after]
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
        self.assertEqual(self.install(self.before), 0)
        record = json.loads(self.receipt.read_text())
        for key in ("version", "device", "inf", *tool.MEMBERS):
            self.assertEqual(record["previous"][key], self.before[key])
        old = Mock()
        old.call.side_effect = [None, self.after, dict(self.before, boot=3)]
        for key in ("device", "inf", "version"):
            wrong = dict(self.after, **{key: "unrelated"})
            with self.assertRaises(RuntimeError):
                tool.rollback(old, wrong, record)
        old.call.assert_not_called()
        self.assertEqual(tool.rollback(old, self.after, record), 0)
        old.reboot.assert_called_once()
        self.assertEqual(old.call.call_args_list[0].args, ("rollback",))

    def test_rollback_checks_the_selected_inf_after_reboot(self):
        self.install(self.before)
        record = json.loads(self.receipt.read_text())
        self.guest.call.side_effect = [None, dict(self.before, boot=3, inf="oem9.inf")]
        with self.assertRaisesRegex(RuntimeError, "Unexpected inf"):
            tool.rollback(self.guest, self.after, record)

    def test_post_reboot_mismatch_fails(self):
        self.guest.call.side_effect = [
            None,
            "backup",
            None,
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

    def interrupt_upgrade(self):
        """Simulate losing the installer reply after Windows accepted the package."""
        self.guest.call.side_effect = [None, "backup", TimeoutError("lost reply"), None]
        with self.assertRaises(TimeoutError):
            self.install(self.before)
        self.guest.reset_mock()
        self.guest.call.side_effect = None
        self.guest.call.return_value = True
        return self.receipt.with_suffix(".pending.json")

    def test_recovered_upgrade_preserves_backup_without_reinstall(self):
        pending = self.interrupt_upgrade()
        original = json.loads(pending.read_text())
        self.assertEqual(self.install(self.after), 0)
        self.guest.call.assert_called_once_with(
            "confirm",
            id=original["id"],
            previous=original["previous"],
            device="gpu",
            inf="oem2.inf",
        )
        self.guest.upload.assert_not_called()
        self.guest.reboot.assert_not_called()
        original["expected"].update(device="gpu", inf="oem2.inf")
        self.assertEqual(json.loads(self.receipt.read_text()), original)
        self.assertFalse(pending.exists())

    def test_rejected_upgrade_reuses_verified_backup_after_reboot(self):
        pending = self.interrupt_upgrade()
        original = json.loads(pending.read_text())
        with self.assertRaisesRegex(RuntimeError, "Restart Windows"):
            self.install(self.before)
        self.guest.call.assert_not_called()
        self.guest.call.side_effect = [True, None, None, None, dict(self.after, boot=3)]
        self.assertEqual(self.install(dict(self.before, boot=2)), 0)
        self.assertEqual(
            [c.args[0] for c in self.guest.call.call_args_list],
            ["confirm", "prepare", "install", "cleanup", "status"],
        )
        self.assertEqual(json.loads(self.receipt.read_text())["id"], original["id"])
        self.assertFalse(pending.exists())

    def test_recovery_refuses_unrelated_or_incomplete_install(self):
        pending = self.interrupt_upgrade()
        original = pending.read_bytes()
        self.receipt.write_text("last upgrade")
        for current in (
            self.before,
            dict(self.after, device="other"),
            dict(self.after, inf="oem1.inf"),
            dict(self.after, x86="stale"),
        ):
            with self.subTest(current=current), self.assertRaises(RuntimeError):
                self.install(current)
        with (
            patch.dict(self.manifest["sha256"], archive="other"),
            self.assertRaisesRegex(RuntimeError, "Unfinished"),
        ):
            self.install(self.after)
        self.guest.call.side_effect = RuntimeError("Backup missing")
        with self.assertRaisesRegex(RuntimeError, "Backup missing"):
            self.install(self.after)
        self.assertEqual(pending.read_bytes(), original)
        self.assertEqual(self.receipt.read_text(), "last upgrade")
        self.guest.reboot.assert_not_called()

    def test_pending_upgrade_blocks_rollback(self):
        target = self.receipt.with_name("local.toml")
        target.write_text(
            f'artifacts = "{target.parent}"\nuuid = "{tool.uuid.UUID(int=0)}"'
        )
        target.with_name(f"rollback-{tool.uuid.UUID(int=0)}.pending.json").touch()
        with patch.object(tool, "Guest") as guest:
            with self.assertRaisesRegex(RuntimeError, "Unfinished"):
                tool.main(["rollback", "--target", str(target)])
            guest.assert_not_called()


class ViewerGuard(unittest.TestCase):
    def test_only_a_proven_other_viewer_is_exempt(self):
        guest = Mock()
        guest.connection.getURI.return_value = "qemu:///system"
        production = Mock()
        production.name.return_value = "win10"
        lab = Mock()
        lab.name.return_value = "lab"
        guest.connection.listAllDomains.return_value = [production, lab]
        key = hashlib.sha256(b"qemu:///system\0win10").hexdigest()
        listener = f"0: 2 0 00010000 0001 01 42 @vqt-1000-{key}"
        with (
            patch.object(
                tool.subprocess, "run", return_value=Mock(returncode=0, stdout="123")
            ),
            patch.object(tool.os, "getuid", return_value=1000),
            patch.object(Path, "read_text", return_value=listener),
            patch.object(Path, "iterdir", return_value=[Path("/proc/123/fd/7")]),
            patch.object(tool.os, "readlink", return_value="socket:[42]") as link,
        ):
            guest.vm = production
            with self.assertRaisesRegex(RuntimeError, "Close the viewer"):
                tool.check_viewer_closed(guest)
            guest.vm = lab
            tool.check_viewer_closed(guest)
            link.return_value = "socket:[43]"
            with self.assertRaisesRegex(RuntimeError, "Close the viewer"):
                tool.check_viewer_closed(guest)


class ReleaseSelection(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.folder = Path(temp.name)
        self.version = "1.0.0.2"
        self.target = {"version": self.version}
        self.manifest = self.folder / "base.toml"
        self.manifest.write_text(
            '[release]\nversion = "1.0.0.1"\n[sha256]\ncertificate = "trusted"\n'
        )
        self.enterContext(patch.object(tool, "MANIFEST", self.manifest))

    def create_release(self, target, artifacts, version):
        """Stand in for the signer writing a new versioned manifest."""
        folder = artifacts / version
        folder.mkdir()
        text = self.manifest.read_text().replace("1.0.0.1", version)
        (folder / "manifest.toml").write_text(text)

    def test_build_once_and_reuse(self):
        with patch.object(
            tool, "package_release", side_effect=self.create_release
        ) as build:
            for action in ("deploy", "check", "verify", "deploy"):
                selected = tool.select_manifest(self.target, self.folder, action)
                self.assertEqual(selected["release"]["version"], self.version)
            build.assert_called_once_with(self.target, self.folder, self.version)

    def test_no_build_during_checks_or_for_invalid_versions(self):
        with patch.object(tool, "package_release") as build:
            self.assertEqual(
                tool.select_manifest({}, self.folder, "deploy"),
                tomllib.loads(self.manifest.read_text()),
            )
            for action in ("check", "verify"):
                with self.assertRaises(FileNotFoundError):
                    tool.select_manifest(self.target, self.folder, action)
            for version in ("../escape", "1.0.2", "1.0.0.65536", "1.0.0.02", 123):
                with self.subTest(version=version), self.assertRaises(ValueError):
                    tool.select_manifest({"version": version}, self.folder, "deploy")
            build.assert_not_called()

    def test_wrong_version_or_certificate_is_rejected(self):
        self.create_release(self.target, self.folder, self.version)
        path = self.folder / self.version / "manifest.toml"
        original = path.read_text()
        for value in (self.version, "trusted"):
            path.write_text(original.replace(value, "other"))
            with self.assertRaises(ValueError):
                tool.select_manifest(self.target, self.folder, "deploy")

    def test_short_download_closes_guest_file(self):
        guest = Mock()
        guest.agent.side_effect = [
            42,
            {"buf-b64": "YQ==", "count": 2, "eof": True},
            None,
        ]
        with self.assertRaisesRegex(OSError, "Incomplete download"):
            Guest.download(guest, "driver.zip")
        guest.agent.assert_called_with("file-close", handle=42)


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
