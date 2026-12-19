#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/../.."
version=${1:-$(uname -r)}
mkdir -p build/wheel-root/dev
cc -Wall -O2 -static tools/wheel/guest.c -o build/wheel-root/init
module=$(modinfo -k "$version" -n virtio_input)
case $module in
  *.xz) xz -dc "$module" ;;
  *.zst) zstd -dc "$module" ;;
  *.ko) cat "$module" ;;
  *) exit 1 ;;
esac >build/wheel-root/virtio_input.ko
(cd build/wheel-root && printf '%s\n' dev init virtio_input.ko | cpio --quiet -o -H newc) >build/wheel.cpio
