"""Exercise the actual Codex commands against disposable Git worktrees."""

import fcntl
import importlib.util
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

HOOKS = Path(__file__).resolve().parents[1] / ".codex"


def init_repo(path):
    """Create an isolated Git repository with one empty commit."""
    path.mkdir()
    git = ["git", "-c", "core.hooksPath=/dev/null", "-C", path]
    subprocess.run([*git, "init", "-q", "-b", "main"], check=True)
    identity = ["-c", "user.name=Test", "-c", "user.email=test@example.invalid"]
    subprocess.run(
        [
            *git,
            *identity,
            "commit",
            "-qm",
            "Initialized test",
            "--allow-empty",
            "--no-gpg-sign",
        ],
        check=True,
    )
    return git


class CodexGuard(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        folder = tempfile.TemporaryDirectory()
        cls.addClassCleanup(folder.cleanup)
        base = Path(folder.name)
        cls.main = base / "main checkout"
        cls.feature = base / "feature"
        cls.detached = base / "detached"
        git = init_repo(cls.main)
        subprocess.run(
            [*git, "worktree", "add", "-q", "-b", "feat/work", cls.feature], check=True
        )
        subprocess.run(
            [*git, "worktree", "add", "-q", "--detach", cls.detached], check=True
        )

        config = cls.main / ".codex"
        config.mkdir()
        shutil.copy(HOOKS / "guard.py", config)
        spec = importlib.util.spec_from_file_location("guard", config / "guard.py")
        cls.guard = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(cls.guard)
        cls.hooks = json.loads((HOOKS / "hooks.json").read_bytes())["hooks"]
        (cls.feature / "back").symlink_to(cls.main)
        (cls.feature / "host").mkdir()

    def run_hook(self, cwd, command=None, *, patch=False, blocked=False, session=None):
        """Pass tool input as JSON only. Never run the candidate shell commands."""
        name = "SessionStart" if command is None else "PreToolUse"
        event = {"hook_event_name": name, "cwd": str(cwd)}
        group = self.hooks[name][0]
        if command is not None:
            tool = "apply_patch" if patch else "Bash"
            self.assertRegex(tool, group["matcher"])
            event.update(tool_name=tool, tool_input={"command": command})
        result = subprocess.run(
            ["sh", "-c", group["hooks"][0]["command"]],
            cwd=session or self.feature / "host",
            input=json.dumps(event),
            check=False,
            capture_output=True,
            text=True,
            timeout=5,
        )
        self.assertEqual(
            result.returncode, 2 if blocked else 0, (command, result.stderr)
        )
        if blocked:
            self.assertNotIn("Traceback", result.stderr)
            self.assertTrue(result.stderr)
        return result.stdout + result.stderr

    def test_startup(self):
        self.assertIn("feat/work", self.run_hook(self.feature))
        self.assertIn("main", self.run_hook(self.main))

    def test_index_lock_recovery(self):
        lock = self.main / ".git/index.lock"
        lock.touch()
        self.addCleanup(lock.unlink, missing_ok=True)
        message = self.run_hook(self.main, "unlink .git/index.lock", blocked=True)
        self.assertIn("--clear-stale-index-lock", message)
        self.run_hook(self.feature, message.split("run ", 1)[1])
        self.run_hook(self.main, "git merge --ff-only origin/main")
        script = self.main / ".codex/guard.py"
        command = [sys.executable, "-I", script, "--clear-stale-index-lock"]
        result = subprocess.run(
            command, cwd=self.feature, check=False, capture_output=True
        )
        self.assertEqual(result.returncode, 2)
        self.assertIn(b"unverified index lock", result.stderr)
        result = subprocess.run(
            [*command, "extra"], check=False, capture_output=True, input=b""
        )
        self.assertIn(b"Unsupported arguments", result.stderr)
        directory = os.open(lock.parent, os.O_DIRECTORY)
        try:
            fcntl.flock(directory, fcntl.LOCK_EX | fcntl.LOCK_NB)
            result = subprocess.run(command, check=False, capture_output=True)
            self.assertEqual(result.returncode, 2)
            self.assertNotIn(b"unverified index lock", result.stderr)
        finally:
            os.close(directory)

        # Simulate a reboot without changing the clock or any real Git lock.
        with patch.object(self.guard, "boot_time", return_value=float("inf")):
            with lock.open(), self.assertRaises(SystemExit):
                self.guard.clear_stale_index_lock()
            self.assertTrue(lock.exists())
            self.guard.clear_stale_index_lock()
            self.assertFalse(lock.exists())

    def test_index_lock_replaced_during_check(self):
        lock = self.main / ".git/index.lock"
        lock.touch()
        original = lock.stat().st_ino
        self.addCleanup(lock.unlink, missing_ok=True)

        def replace_lock(args, **kwargs):
            replacement = lock.with_suffix(".new")
            replacement.touch()
            replacement.replace(lock)
            return subprocess.CompletedProcess(args, 1, b"", b"")

        with (
            patch.object(self.guard, "boot_time", return_value=float("inf")),
            patch.object(subprocess, "run", replace_lock),
            self.assertRaises(SystemExit),
        ):
            self.guard.clear_stale_index_lock()
        self.assertNotEqual(lock.stat().st_ino, original)

    def test_index_lock_requires_usage_check(self):
        lock = self.main / ".git/index.lock"
        lock.touch()
        self.addCleanup(lock.unlink, missing_ok=True)
        error = subprocess.CompletedProcess(["fuser"], 1, b"", b"cannot inspect file")
        with (
            patch.object(self.guard, "boot_time", return_value=float("inf")),
            patch.object(subprocess, "run", return_value=error),
            self.assertRaises(SystemExit),
        ):
            self.guard.clear_stale_index_lock()
        self.assertTrue(lock.exists())

    def test_index_lock_rejects_unsafe_files(self):
        lock = self.main / ".git/index.lock"
        self.addCleanup(lock.unlink, missing_ok=True)
        with patch.object(self.guard, "boot_time", return_value=float("inf")):
            lock.write_bytes(b"partial index")
            with self.assertRaises(SystemExit):
                self.guard.clear_stale_index_lock()
            self.assertEqual(lock.read_bytes(), b"partial index")
            lock.unlink()
            other = self.main / "other"
            other.touch()
            self.addCleanup(other.unlink)
            lock.symlink_to(other)
            with self.assertRaises(SystemExit):
                self.guard.clear_stale_index_lock()
            self.assertTrue(lock.is_symlink())
            lock.unlink()
            lock.hardlink_to(other)
            with self.assertRaises(SystemExit):
                self.guard.clear_stale_index_lock()
            self.assertTrue(lock.samefile(other))

    def test_patch_checks_every_destination(self):
        for cwd in (self.main, self.detached):
            for action in ("Add File", "Update File", "Delete File"):
                self.run_hook(
                    cwd,
                    f"*** Begin Patch\n*** {action}: file\n*** End Patch",
                    patch=True,
                    blocked=True,
                )
        self.run_hook(self.main, "*** Update File: ../feature/host/a.cpp", patch=True)
        self.run_hook(
            self.feature,
            "*** Update File: a\n*** Move to: back/b",
            patch=True,
            blocked=True,
        )
        self.run_hook(
            self.feature,
            f"*** Add File: a\n*** Delete File: {self.main}/b",
            patch=True,
            blocked=True,
        )

    def test_inspection_build_and_isolation(self):
        for command in (
            "git status -sb; git diff --check; git worktree list",
            "git clean -nd",
            "rg '>' host",
            "printf '>'",
            "(cd ../feature && git add host/a.cpp)",
            "git worktree add -b feat/fix ../fix HEAD",
            "rg 'git add .|sed -i' host | head -10",
            "cmake --build build -j$(nproc) 2>&1 | tail",
            'cmake --install build --prefix "$HOME/.local"',
            "ctest --test-dir build --output-on-failure",
            "git diff > build/changes.patch",
            "cd ../feature && git add host/a.cpp",
            "python3 -c 'print(open(\"a\").read())'",
            "python3 - <<'PY'\nif 4 > 3: print('ok')\nPY",
            'python3 -c \'Path("/tmp/probe").write_text("x")\'',
        ):
            self.run_hook(self.main, command)

    def test_shell_writes(self):
        for command in (
            "git add host/a.cpp",
            "git checkout -- host/a.cpp",
            "git checkout .",
            "git --no-pager add a",
            "git status # inspect\ntouch a",
            "cd ../feature/missing; touch a",
            "cd ../feature | cat; touch a",
            "(cd ../feature && git status); touch a",
            "sed -Ei 's/x/y/' a",
            "sed -i -es/x/y/ a",
            "git clean -fd",
            "echo x > host/a.cpp",
            "printf x | tee -a a",
            "sed -i s/a/b/ a",
            "git status\ntouch a",
            'python3 -c \'open("a", "w").close()\'',
            "python3 - <<'PY'\np = Path('a')\np.write_text('x')\nPY",
            "bash -lc 'rm a'",
        ):
            self.run_hook(self.main, command, blocked=True)
        self.run_hook(
            self.feature, 'git -C "../main checkout" commit -m Test', blocked=True
        )
        self.run_hook(self.feature, "cp sample back/a", blocked=True)
        self.run_hook(self.feature, "(cd back && rm a)", blocked=True)
        self.run_hook(self.feature, "bash -l -c 'touch back/a'", blocked=True)
        self.run_hook(self.feature, "sed -i s/a/b/ host/a.cpp")
        self.run_hook(
            self.feature,
            "python3 - <<'PY'\nPath('back/a').write_text('x')\nPY",
            blocked=True,
        )

    def test_submodule_branch(self):
        module = self.feature / "nested"
        git = init_repo(module)
        for args, blocked in (
            ([], True),
            (["--detach"], True),
            (["-c", "feat/fix"], False),
        ):
            if args:
                subprocess.run([*git, "switch", "-q", *args], check=True)
            self.run_hook(module, "*** Update File: a", patch=True, blocked=blocked)
            self.run_hook(self.feature, "git -C nested add a", blocked=blocked)

    def test_submodule_from_primary_checkout(self):
        module = self.main / "qemu"
        git = init_repo(module)
        head = subprocess.check_output([*git, "rev-parse", "HEAD"], text=True).strip()
        # A gitlink lets Git identify the superproject without cloning a remote.
        subprocess.run(
            [
                "git",
                "-C",
                self.main,
                "update-index",
                "--add",
                "--cacheinfo",
                f"160000,{head},qemu",
            ],
            check=True,
        )
        self.run_hook(module, "git status", session=module)
        self.run_hook(module, "touch a", session=module, blocked=True)
        subprocess.run([*git, "switch", "-q", "-c", "feat/usb"], check=True)
        self.run_hook(module, "touch a", session=module)
        self.run_hook(module, "touch hw/usb/dev-ptp.c", session=module, blocked=True)

    def test_project_invariants(self):
        for name in ("dev-ptp.c", "ptp-protocol.h", "ptp-descriptor.h"):
            self.run_hook(
                self.feature,
                f"*** Update File: qemu/hw/usb/{name}",
                patch=True,
                blocked=True,
            )
        self.run_hook(
            self.feature, "*** Update File: qemu-usb-ptp/dev-ptp.c", patch=True
        )
        self.run_hook(
            self.feature,
            "python3 qemu-usb-ptp/tools/install_qemu_ptp.py --replace qemu",
        )
        for command in (
            "git add -A",
            "git add --update --",
            "git restore .",
            "git checkout -f HEAD",
            "git commit -qam Test",
            "git worktree remove --force ../feature",
            "git commit -am Test",
            "git reset --hard HEAD",
            "git push --force",
            'cp build/virt-viewer-qt "$HOME/.local/bin/virt-viewer-qt"',
            'install -m 755 -t "$HOME/.local/bin" build/virt-viewer-qt',
            "qemu-img create -f qcow2 disk.qcow2 1G",
            "touch qemu/hw/usb/dev-ptp.c",
        ):
            self.run_hook(self.feature, command, blocked=True)
