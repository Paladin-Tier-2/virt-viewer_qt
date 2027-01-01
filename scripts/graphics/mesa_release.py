"""Build Mesa and Yttrium, sign on Windows and validate the resulting release."""

import hashlib
import io
import json
import re
import subprocess
import sys
import tempfile
import tomllib
import uuid
import zipfile
from contextlib import contextmanager
from pathlib import Path

if __package__:
    from .guest_agent import Guest
else:
    from guest_agent import Guest

GRAPHICS = Path(__file__).resolve().parent
ROOT = GRAPHICS.parent.parent
MANIFEST = ROOT / "drivers/manifest.toml"
MESA = ROOT / "virtio-win-mesa"
YTTRIUM = ROOT / "yttrium-virtio-gpu"
DLL = "src/gallium/targets/d3d10umd/viogpu_d3d10.dll"
MEMBERS = {
    "kernel": "viogpu3d.sys",
    "x64": "x64/viogpu_d3d10_x64.dll",
    "x86": "x86/viogpu_d3d10_x86.dll",
}


def source_pins() -> dict:
    """Read the two submodule commits recorded by the parent repository."""
    pins = {}
    for name, repo in (("mesa", "virtio-win-mesa"), ("yttrium", "yttrium-virtio-gpu")):
        pins[name] = subprocess.check_output(
            ["git", "rev-parse", f"HEAD:{repo}"], cwd=ROOT, text=True
        ).strip()
    return pins


def check_architecture(data: bytes, arch: str):
    """Reject swapped DLLs before their hashes become the release reference."""
    offset = int.from_bytes(data[60:64], "little")
    if data[:2] != b"MZ" or data[offset : offset + 4] != b"PE\0\0":
        raise ValueError(f"Invalid PE header for {arch}")
    machine = int.from_bytes(data[offset + 4 : offset + 6], "little")
    if machine != {"x64": 0x8664, "x86": 0x014C}[arch]:
        raise ValueError(f"Wrong machine type for {arch}")


def build_drivers(kits: Path | None = None) -> Path:
    """Stage both Mesa DLLs and, when kits are supplied, a fresh Yttrium SYS."""
    base = tomllib.loads(MANIFEST.read_text())
    pins = source_pins()
    if not kits and pins["yttrium"] != base["release"]["yttrium"]:
        raise ValueError("Yttrium changed. Use python3 scripts/deploy-mesa.py package")
    for name, repo in (("mesa", MESA), ("yttrium", YTTRIUM)):
        head = subprocess.check_output(
            ["git", "rev-parse", "HEAD"], cwd=repo, text=True
        )
        changes = subprocess.check_output(["git", "status", "--porcelain"], cwd=repo)
        if head.strip() != pins[name] or changes:
            raise ValueError(f"Build from a clean {name} checkout at the committed pin")

    if base["release"]["yttrium"] != pins["yttrium"]:
        changed = subprocess.check_output(
            [
                "git",
                "diff",
                "--name-only",
                base["release"]["yttrium"],
                "HEAD",
                "--",
                "viogpu/viogpuap",
                "viogpu/viogpusc",
                "viogpu/viogpu3d/viogpu3d_x64_wow64.inx",
            ],
            cwd=YTTRIUM,
        )
        if changed:
            raise ValueError(
                "The Windows helpers or INF changed. Rebuild the base package with the WDK."
            )

    stage = MESA / "build/package"
    stage.mkdir(exist_ok=True)
    metadata = stage / "build.json"
    metadata.unlink(missing_ok=True)
    hashes = {}
    for arch in ("x64", "x86"):
        build = MESA / "build" / arch
        paths = json.loads((build / "meson-info/meson-info.json").read_text())[
            "directories"
        ]
        if Path(paths["source"]) != MESA or Path(paths["build"]) != build:
            raise ValueError(f"Reconfigure the {arch} Meson build in this checkout")
        subprocess.run(["ninja", "-C", build, DLL], check=True)
        data = (build / DLL).read_bytes()
        check_architecture(data, arch)
        dest = stage / MEMBERS[arch]
        dest.parent.mkdir(exist_ok=True)
        dest.write_bytes(data)
        hashes[arch] = hashlib.sha256(data).hexdigest()

    if kits:
        log = YTTRIUM / "build/x64/yttrium.log"
        log.parent.mkdir(parents=True, exist_ok=True)
        print(f"Building Yttrium (log: {log})…", flush=True)
        with log.open("w") as stream:
            result = subprocess.run(
                [GRAPHICS / "yttrium/build-yttrium.sh", kits],
                check=False,
                stdout=stream,
                stderr=subprocess.STDOUT,
            )
        if result.returncode:
            raise RuntimeError(f"Yttrium build failed. See {log}")
        kernel = (YTTRIUM / "build/x64/viogpu3d.sys").read_bytes()
        check_architecture(kernel, "x64")
        (stage / MEMBERS["kernel"]).write_bytes(kernel)
        hashes["unsigned_kernel"] = hashlib.sha256(kernel).hexdigest()

    # Validate the base kernel separately from the replacement before signing.
    record = {
        **pins,
        **hashes,
        "base": base["sha256"]["archive"],
        "kernel": base["sha256"]["kernel"],
        "signer": base["release"]["signer"],
    }
    metadata.write_text(json.dumps(record, indent=2))
    print(f"Ready for signing: {stage}")
    return stage


@contextmanager
def signing_guest(config: dict):
    """Start the configured lab only when needed and leave existing sessions alone."""
    lab = config.get("lab")
    started = False
    if lab:
        import libvirt

        lab = Path(lab).expanduser()
        with libvirt.open(config["uri"]) as connection:
            running = any(
                vm.isActive() and vm.UUIDString() == config["uuid"]
                for vm in connection.listAllDomains()
            )
        if not running:
            print("Starting the signing lab…", flush=True)
            subprocess.run(
                [
                    sys.executable,
                    "syslab.py",
                    "--qemu",
                    "qemu",
                    "--rate",
                    "240000",
                    "--disk",
                    "ytrial",
                ],
                cwd=lab,
                check=True,
            )
            started = True
    try:
        yield Guest(config, GRAPHICS / "windows/package-mesa.ps1")
    finally:
        if started:
            subprocess.run([sys.executable, "offline.py"], cwd=lab, check=True)


def package_release(target: dict, artifacts: Path, version: str):
    """Build and sign a versioned release without installing it on either guest."""
    base = tomllib.loads(MANIFEST.read_text())
    if tuple(map(int, version.split("."))) <= tuple(
        map(int, base["release"]["version"].split("."))
    ):
        raise ValueError("Choose a version newer than the base release")
    output = artifacts / version
    if output.exists():
        raise FileExistsError(f"Release directory already exists: {output}")
    archive = (artifacts / base["release"]["archive"]).read_bytes()
    if hashlib.sha256(archive).hexdigest() != base["sha256"]["archive"]:
        raise ValueError("Base archive SHA-256 mismatch")

    if "signing" not in target:
        raise ValueError("Configure [signing] in local.toml to build a new release")
    signing = target["signing"]
    stage = build_drivers(Path(signing["kits"]).expanduser())
    build = json.loads((stage / "build.json").read_text())
    with tempfile.TemporaryDirectory(dir=artifacts) as tmp:
        folder = Path(tmp) / version
        folder.mkdir()
        with signing_guest(signing) as guest:
            print(f"Signing {version} on {signing['domain']}…", flush=True)
            sign_package(guest, signing["tools"], archive, stage, folder)
        manifest = tomllib.loads((folder / "manifest.toml").read_text())
        if (
            manifest["release"]["version"] != version
            or manifest["sha256"]["certificate"] != base["sha256"]["certificate"]
            or any(manifest["sha256"][arch] != build[arch] for arch in ("x64", "x86"))
        ):
            raise ValueError("Signed release differs from the requested build")
        check_package(manifest, Path(tmp))
        folder.rename(output)


def sign_package(guest: Guest, tools: str, archive: bytes, stage: Path, folder: Path):
    """Send only the build inputs and retrieve the signed release, keeping the key in Windows."""
    params = {"id": uuid.uuid4().hex, "version": folder.name, "tools": tools}
    remote = guest.call("prepare", **params)
    try:
        guest.upload(remote + r"\base.zip", archive)
        for name in ("build.json", *MEMBERS.values()):
            guest.upload(
                remote + "\\" + name.replace("/", "\\"), (stage / name).read_bytes()
            )
        release = guest.call("package", **params)
        for name in ("manifest.toml", "signer.cer", "driver.zip"):
            (folder / name).write_bytes(guest.download(release + "\\" + name))
    finally:
        guest.call("cleanup", **params)


def package_files(package: zipfile.ZipFile) -> dict:
    """Index Windows ZIP entries by relative path, rejecting ambiguous names."""
    members = {}
    for raw in package.namelist():
        name = raw.replace("\\", "/").lower()
        if name.startswith("/") or ":" in name or ".." in name.split("/"):
            raise ValueError(f"Unsafe package path {raw}")
        if name in members:
            raise ValueError(f"Duplicate package path {raw}")
        members[name] = raw
    if package.testzip() is not None or "viogpu3d.cat" not in members:
        raise ValueError("Damaged package or missing catalog")
    return members


def check_package(manifest: dict, artifacts: Path) -> tuple[bytes, bytes]:
    """Check pins, archive contents and signer identity. Return the exact bytes to upload."""
    release = manifest["release"]
    hashes = manifest["sha256"]
    for name, pin in source_pins().items():
        if pin != release[name]:
            raise ValueError(f"Manifest differs from the committed {name} pin")

    archive = (artifacts / release["archive"]).read_bytes()
    cert = (artifacts / release["certificate"]).read_bytes()
    if hashlib.sha256(archive).hexdigest() != hashes["archive"]:
        raise ValueError("Archive SHA-256 mismatch")
    if hashlib.sha256(cert).hexdigest() != hashes["certificate"]:
        raise ValueError("Certificate SHA-256 mismatch")
    # Windows indexes DER certificates by their SHA-1 thumbprint.
    if hashlib.sha1(cert).hexdigest() != release["signer"].lower():
        raise ValueError("Signer mismatch")

    with zipfile.ZipFile(io.BytesIO(archive)) as package:
        members = package_files(package)
        inf = package.read(members["viogpu3d.inf"]).decode("ascii")
        version = re.search(r"(?im)^\s*DriverVer\s*=\s*[^,]+,\s*([\d.]+)\s*$", inf)
        if not version or version[1] != release["version"]:
            raise ValueError("INF version mismatch")
        for key, name in MEMBERS.items():
            if hashlib.sha256(package.read(members[name])).hexdigest() != hashes[key]:
                raise ValueError(f"{name} mismatch")
    return archive, cert


if __name__ == "__main__":
    build_drivers()
