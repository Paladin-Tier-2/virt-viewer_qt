#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "$0")"
trace=$(mktemp -d "build/physical-wheel-XXXXXX")
printf 'Wheel capture in %s/%s\n' "$PWD" "$trace"
VQT_WHEEL_TRACE=1 VQT_WHEEL_PACE=${VQT_WHEEL_PACE:-0} ./build/virt-viewer-qt "$@" 2>&1 |
    awk -v tracefile="$trace/qt.log" '/^(wheel|sent) / {print > tracefile; fflush(tracefile); next} {print; fflush()}'
if [[ -s $trace/qt.log ]]; then
    python3 tools/wheel/analyze.py "$trace"
else
    echo "No mouse wheel input. Close an existing viewer for this domain before testing."
fi
