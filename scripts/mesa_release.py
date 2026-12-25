"""Build the Windows Mesa DLLs and validate a signed release offline."""

import hashlib
import io
import json
import re
import subprocess
import tomllib
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MANIFEST = ROOT / "drivers/manifest.toml"
MESA = ROOT / "virtio-win-mesa"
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


def build_mesa():
    """Stage both DLLs and their build metadata for a Mesa-only package update."""
    base = tomllib.loads(MANIFEST.read_text())
    pins = source_pins()
    if pins["yttrium"] != base["release"]["yttrium"]:
        raise ValueError("A kernel change requires a new signed Yttrium base package")
    head = subprocess.check_output(
        ["git", "rev-parse", "HEAD"], cwd=MESA, text=True
    ).strip()
    changes = subprocess.check_output(["git", "status", "--porcelain"], cwd=MESA)
    if head != pins["mesa"] or changes:
        raise ValueError(
            "Build from a clean Mesa checkout at the committed submodule pin"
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

    # The unchanged kernel and signer belong to the approved base archive.
    record = {
        **pins,
        **hashes,
        "base": base["sha256"]["archive"],
        "kernel": base["sha256"]["kernel"],
        "signer": base["release"]["signer"],
    }
    metadata.write_text(json.dumps(record, indent=2))
    print(f"Ready for signing: {stage}")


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
    build_mesa()
