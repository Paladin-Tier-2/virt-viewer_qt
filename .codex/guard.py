"""Codex PreToolUse policy for virt-viewer-qt and its linked worktrees."""

import ast
import fcntl
import itertools
import json
import os
import re
import shlex
import stat
import subprocess
import sys
from functools import cache
from pathlib import Path

PROJECT = Path(__file__).resolve().parents[1]
INDEX_LOCK = PROJECT / ".git/index.lock"
PATCH_PATH = re.compile(
    r"^\*\*\* (?:Add File|Update File|Delete File|Move to): (.+)$", re.MULTILINE
)
HEREDOC = re.compile(
    r"""<<-?[ \t]*['"]?(\w+)['"]?([^\n]*)\n(.*?)^\t*\1$""", re.MULTILINE | re.DOTALL
)
# Separate operators before removing quotes. In rg '>' host the '>' is data.
SHELL_TOKEN = re.compile(
    r"""(?P<comment>\#[^\n]*) | (?P<fd>\d*[<>]&[\d-]+)
      | (?P<redirect> >\| | &?>>? )
      | (?P<separator> && | \|\| | [();&|\n] )
      | (?P<word>(?:'[^']*' | "(?:\\.|[^"\\])*" | \\. | [^\s;|&()>'"\\])+)
    """,
    re.VERBOSE,
)
PTP_COPIES = {"dev-ptp.c", "ptp-protocol.h", "ptp-descriptor.h"}
DISK_IMAGES = {".qcow", ".qcow2", ".vhd", ".vhdx", ".vmdk", ".iso", ".raw", ".img"}
VIEWER = Path.home() / ".local/bin/virt-viewer-qt"
GIT_WRITES = {
    "add",
    "stage",
    "commit",
    "apply",
    "restore",
    "rm",
    "mv",
    "reset",
    "am",
    "cherry-pick",
    "rebase",
    "revert",
}


def deny(reason):
    """Stop the tool and return a corrective message to Codex."""
    print(reason, file=sys.stderr)
    sys.exit(2)


@cache
def worktrees():
    """Read Git's current branches once per tool call, including detached trees."""
    output = subprocess.check_output(
        ["git", "-C", PROJECT, "worktree", "list", "--porcelain", "-z"], text=True
    )
    trees = {}
    for entry in output.strip("\0").split("\0\0"):
        fields = {}
        for line in entry.split("\0"):
            key, _, value = line.partition(" ")
            fields[key] = value
        root = Path(fields["worktree"]).resolve()
        trees[root] = fields.get("branch", "detached HEAD").removeprefix("refs/heads/")
    return trees


def boot_time():
    """Return the Linux boot timestamp, failing closed if it is unavailable."""
    for line in Path("/proc/stat").read_text().splitlines():
        if line.startswith("btime "):
            return int(line.split()[1])
    deny("Cannot establish when the system booted.")


def clear_stale_index_lock():
    """Remove only an unused, empty primary index lock left from a previous boot."""
    directory = os.open(INDEX_LOCK.parent, os.O_DIRECTORY | os.O_NOFOLLOW)
    try:
        # Two recoveries must not both validate the same lock before unlinking it.
        fcntl.flock(directory, fcntl.LOCK_EX | fcntl.LOCK_NB)
        info = os.lstat(INDEX_LOCK.name, dir_fd=directory)
        if (
            not stat.S_ISREG(info.st_mode)
            or info.st_uid != os.getuid()
            or info.st_nlink != 1
            or info.st_size
            or info.st_ctime >= boot_time()
        ):
            deny(f"Refusing to remove an unverified index lock at {INDEX_LOCK}.")

        users = subprocess.run(
            ["fuser", INDEX_LOCK], check=False, capture_output=True, timeout=3
        )
        if users.returncode != 1 or users.stdout or users.stderr:
            deny(f"Cannot confirm that {INDEX_LOCK} is unused.")
        if os.lstat(INDEX_LOCK.name, dir_fd=directory) != info:
            deny(f"Index lock changed during inspection at {INDEX_LOCK}.")
        os.unlink(INDEX_LOCK.name, dir_fd=directory)
        print(f"Removed stale index lock at {INDEX_LOCK}.")
    finally:
        os.close(directory)


def resolve(cwd, name):
    """Resolve relative paths and existing symlinks before deciding where an edit lands."""
    return (cwd / Path(os.path.expandvars(name)).expanduser()).resolve()


def checkout(path):
    """Find the innermost project worktree, including paths that do not yet exist."""
    trees = worktrees()
    return next((p for p in (path, *path.parents) if p in trees), None)


def check_target(path):
    """Protect the actual destination, even when called from a different checkout."""
    if path == VIEWER.resolve():
        deny('Install the viewer with cmake --install build --prefix "$HOME/.local".')

    root = checkout(path)
    if root is None:
        return

    relative = path.relative_to(root)
    if relative.parent == Path("qemu/hw/usb") and path.name in PTP_COPIES:
        deny("Edit qemu-usb-ptp first, then sync with its tools/install_qemu_ptp.py.")
    if path.suffix.lower() in DISK_IMAGES:
        deny(
            "Keep VM disks and installation media in the separate virt-viewer-test workspace."
        )
    # Each initialized submodule has its own branch and build tree.
    if relative.parts and (root / relative.parts[0] / ".git").exists():
        root = root / relative.parts[0]
        branch = (
            subprocess.check_output(
                ["git", "-C", root, "branch", "--show-current"], text=True
            ).strip()
            or "detached HEAD"
        )
    else:
        branch = worktrees()[root]
    if path.is_relative_to(root / "build"):
        return
    if branch in {"main", "master", "detached HEAD"}:
        if path == INDEX_LOCK:
            deny(
                "Stop Git activity first. For a lock left before reboot, run "
                f"python3 -I {shlex.quote(__file__)} --clear-stale-index-lock"
            )
        deny(
            f"{root} is on {branch}. Use an existing feature branch or create a "
            "linked worktree with git worktree add -b <branch> <path> HEAD."
        )


def check_patch(cwd, patch):
    """Check both ends of a move and every file in a multi-file patch."""
    paths = PATCH_PATH.findall(patch)
    if not paths:
        deny(
            "Could not identify the files in the patch. Use explicit apply_patch paths."
        )
    for name in paths:
        check_target(resolve(cwd, name.rstrip("\r")))


def check_git(cwd, args):
    """Allow inspection and worktree creation while guarding common Git mutations."""
    while args and args[0].startswith("-"):
        flag = args.pop(0)
        if flag in {"-C", "-c"} and args:
            value = args.pop(0)
            if flag == "-C":
                cwd = resolve(cwd, value)
    if not args or checkout(cwd) is None:
        return

    action, *options = args
    flags = {o for o in options if o.startswith("-")}
    paths = [o for o in options if not o.startswith("-")]
    force = flags & {"-f", "--force"}
    if action == "clean" and not any(
        o == "--dry-run" or re.fullmatch(r"-[dfixXq]*n[dfixXqn]*", o) for o in flags
    ):
        deny("Remove only known task artifacts by name. Do not sweep the checkout.")
    if action in {"restore", "checkout", "switch"} and (
        force or set(paths) & {".", ":/"}
    ):
        deny("Preserve existing edits. Avoid forced switches and broad restores.")
    if action == "worktree" and "remove" in paths and force:
        deny("Inspect outstanding work before removing a worktree without --force.")
    if action in {"add", "stage"} and (not paths or set(paths) & {".", ":/"}):
        deny("Stage just the task's files by name to preserve unrelated work.")
    if action == "commit" and any(
        o == "--all" or re.match(r"-[qvs]*a", o) for o in flags
    ):
        deny("Review and commit only the staged task files.")
    if action == "reset" and "--hard" in flags:
        deny("Preserve existing work. Avoid git reset --hard.")
    if action == "push" and (force or "--mirror" in flags):
        deny("Do not overwrite remote history.")

    checkout_files = action == "checkout" and (
        "--" in flags or any((cwd / path).exists() for path in paths)
    )
    stash_write = action == "stash" and (not paths or paths[0] not in {"show", "list"})
    if action in GIT_WRITES or checkout_files or stash_write:
        repo = subprocess.check_output(
            ["git", "-C", cwd, "rev-parse", "--show-toplevel"], text=True
        )
        check_target(Path(repo.strip()).resolve())


def shell_commands(command):
    """Return one simple command, its output paths and the following separator."""
    command = HEREDOC.sub(lambda m: "<< " + shlex.quote(m[3]) + m[2], command)
    args, outputs = [], []
    redirect = False
    for token in SHELL_TOKEN.finditer(command + "\n"):
        if token.lastgroup == "redirect":
            redirect = True
        elif token.lastgroup == "word":
            word = shlex.split(token[0])[0]
            if redirect:
                outputs.append(word)
                redirect = False
            else:
                args.append(word)
        elif token.lastgroup == "separator":
            yield args, outputs, token[0]
            args, outputs = [], []
            redirect = False


def check_python(cwd, source):
    """Check literal file destinations in inline Python without evaluating the code."""
    try:
        tree = ast.parse(source)
    except SyntaxError:
        return
    for call in ast.walk(tree):
        if not isinstance(call, ast.Call):
            continue
        fn = call.func
        if isinstance(fn, ast.Attribute) and fn.attr in {
            "write_bytes",
            "write_text",
            "unlink",
            "touch",
        }:
            path = fn.value
        elif isinstance(fn, ast.Name) and fn.id == "open" and call.args:
            mode = next((kw.value for kw in call.keywords if kw.arg == "mode"), None)
            if len(call.args) > 1:
                mode = call.args[1]
            if not isinstance(mode, ast.Constant) or not set("awx+") & set(
                str(mode.value)
            ):
                continue
            path = call.args[0]
        else:
            continue
        if (
            isinstance(path, ast.Call)
            and isinstance(path.func, ast.Name)
            and path.func.id == "Path"
            and len(path.args) == 1
        ):
            path = path.args[0]
        if isinstance(path, ast.Constant) and isinstance(path.value, str):
            check_target(resolve(cwd, path.value))
        else:
            check_target(cwd)


def check_copy(cwd, program, args):
    """Check destination directories and both ends of a move."""
    if "-t" in args:
        index = args.index("-t")
        destination = args.pop(index + 1)
    else:
        destination = args.pop()
    sources = [arg for arg in args if not arg.startswith("-")]
    if program == "ln" and not sources:
        sources, destination = [destination], "."
    target = resolve(cwd, destination)
    if target.is_dir() and sources:
        for source in sources:
            check_target((target / Path(source).name).resolve())
    else:
        check_target(target)
    if program == "mv":
        for source in sources:
            check_target(resolve(cwd, source))


def check_shell(cwd, command):
    """Catch common shell edits. A command hook cannot sandbox arbitrary programs."""
    parents = []
    previous = None
    for args, outputs, separator in shell_commands(command):
        for output in outputs:
            check_target(resolve(cwd, output))
        while args and (args[0] in {"env", "command"} or re.match(r"\w+=", args[0])):
            args.pop(0)
        program = Path(args.pop(0)).name if args else ""
        paths = [arg for arg in args if not arg.startswith("-")]
        if (
            program == "cd"
            and paths
            and previous != "|"
            and separator not in {"|", "||", "&"}
        ):
            target = resolve(cwd, paths[0])
            if target.is_dir():
                cwd = target
        elif program == "git":
            check_git(cwd, args)
        elif program in {"cp", "install", "ln", "mv"} and paths:
            check_copy(cwd, program, args)
        elif program in {"tee", "touch", "rm", "truncate", "unlink"}:
            for name in paths:
                check_target(resolve(cwd, name))
        elif program in {"sed", "perl"} and any(
            a.startswith("--in-place") or re.match(r"-[Ernp]*i", a) for a in args
        ):
            for name in paths if any(a.startswith("-e") for a in args) else paths[1:]:
                check_target(resolve(cwd, name))
        elif program == "qemu-img" and paths and paths[0] in {"create", "convert"}:
            for name in paths[1:]:
                if Path(name).suffix.lower() in DISK_IMAGES:
                    check_target(resolve(cwd, name))
        elif program in {"patch", "apply_patch"}:
            deny("Use the apply_patch tool so Codex can check every destination.")
        elif program in {"bash", "sh"} or program.startswith("python"):
            for flag, source in itertools.pairwise(args):
                if flag == "<<" or re.fullmatch(r"-[leu]*c", flag):
                    if program.startswith("python"):
                        check_python(cwd, source)
                    else:
                        check_shell(cwd, source)
                    break
        if separator == "(":
            parents.append(cwd)
        elif separator == ")" and parents:
            cwd = parents.pop()
        previous = separator


def session_context(cwd):
    """Re-establish project scope on startup, resume, fork and compaction."""
    root = checkout(cwd)
    if root is None:
        return
    status = subprocess.check_output(
        ["git", "-C", root, "status", "--short", "--ignore-submodules=dirty"], text=True
    )
    print(
        f"Worktree {root} on {worktrees()[root]}. {len(status.splitlines())} pending paths."
    )
    print(
        "Inspect git status and preserve unrelated edits. Use a feature worktree for experiments. "
        "Keep diagnostics in docs/DEVELOPMENT.md. Implementation alone does not authorize "
        "changes to public documentation, architecture or UX."
    )
    print(
        "Read AGENTS.md (or agents.md). Get an independent read-only review from the "
        "user's chosen reviewer before non-trivial commits. Use short past-tense subjects. "
        "Only commit, merge or push when explicitly requested."
    )


def main():
    """Use the execution directory reported by Codex, independent of the hook's cwd."""
    if sys.argv[1:]:
        if sys.argv[1:] != ["--clear-stale-index-lock"]:
            deny("Unsupported arguments.")
        clear_stale_index_lock()
        return
    event = json.load(sys.stdin)
    cwd = Path(event["cwd"]).resolve()
    if event["hook_event_name"] == "SessionStart":
        session_context(cwd)
        return
    command = event["tool_input"]["command"]
    if event["tool_name"] == "apply_patch":
        check_patch(cwd, command)
    elif event["tool_name"] == "Bash":
        check_shell(cwd, command)


if __name__ == "__main__":
    try:
        main()
    except (
        ValueError,
        IndexError,
        KeyError,
        TypeError,
        OSError,
        subprocess.SubprocessError,
    ) as error:
        deny(f"Could not check the project boundaries: {error}")
