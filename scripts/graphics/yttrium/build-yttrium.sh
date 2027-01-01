#!/usr/bin/env bash
# Cross-build the x64 WDDM kernel with the lab's extracted Windows kits.
set -euo pipefail

scripts=$(cd "$(dirname "$0")" && pwd)
kits=$(realpath "${1:?Pass the directory containing the extracted WDK and SDK}")
root="$scripts/../../../yttrium-virtio-gpu"
gpu="$root/viogpu"
wdk="$kits/microsoft.windows.wdk.x64/c"
sdk="$kits/microsoft.windows.sdk.cpp/c"
version=10.0.26100.0
km="$wdk/Include/$version"
user="$sdk/Include/$version"
lib="$wdk/Lib/$version/km/x64"

mkdir -p "$root/build/x64"
cd "$root/build/x64"
objects=$(mktemp -d yttrium.XXXXXXXX)
trap 'rm -f "$objects"/*.obj "$objects"/driver.tmh "$objects"/virtio.h; rmdir "$objects"' EXIT

# This build has no WPP trace provider. Match Windows' case-insensitive include.
printf '%s\n' '#define WPP_INIT_TRACING(x,y) ((void)0)' '#define WPP_CLEANUP(x) ((void)0)' > "$objects/driver.tmh"
ln -s "$root/VirtIO/VirtIO.h" "$objects/virtio.h"
flags=(
    --target=x86_64-pc-windows-msvc /nologo /c /GS /O2 /Zp8 /Zl /Gy /Oi
    /D_KERNEL_MODE /D_AMD64_ /DAMD64 /D_WIN64 /D_WIN32_WINNT=0x0A00
    /DNTDDI_VERSION=0x0A00000C /DVIOGPU_3D=1 /DWINVER=0x0A00
    -imsvc"$km/km" -imsvc"$km/shared" -imsvc"$user/shared" -imsvc"$km/km/crt"
    -imsvc"$user/ucrt" -imsvc"$user/um"
    -I"$objects" -I"$gpu/viogpu3d" -I"$gpu/common" -I"$gpu/shared" -I"$root/VirtIO"
    /Fo"$objects/"
)
clang-cl "${flags[@]}" /std:c++17 /GR- /EHs-c- "$gpu"/viogpu3d/*.cpp \
    "$gpu"/common/{baseobj,bitops,edid,edid_timings,viogpu_idr,viogpu_pci,viogpu_queue}.cpp
clang-cl "${flags[@]}" -Wno-error=incompatible-function-pointer-types "$root"/VirtIO/*.c
# Clang leaves the Windows port I/O intrinsics as external references.
clang --target=x86_64-pc-windows-msvc -c "$scripts/yttrium-ports.s" -o "$objects/ports.obj"
zig lld-link /driver /tsaware:no /version:10.0 /release /subsystem:native,10.0 \
    /entry:GsDriverEntry /nodefaultlib /opt:ref /opt:icf /machine:x64 \
    /out:viogpu3d.sys "$objects"/*.obj "$lib"/{ntoskrnl,hal,wmilib,displib,bufferoverflowfastfailk}.lib
