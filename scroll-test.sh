#!/usr/bin/env bash
set -euo pipefail

cd -- "$(dirname -- "$0")"
trace=$(mktemp "build/scroll-${VQT_FRAME_PACING:-1}-XXXXXX.log")
printf 'Scroll trace saved to %s/%s\n' "$PWD" "$trace"
VQT_FRAME_TRACE=1 ./build/virt-viewer-qt "$@" 2>&1 |
    awk -v tracefile="$trace" '/^vqt-frame / { print > tracefile; next } { print; fflush() }'
if [[ -s $trace ]]; then
    python3 tools/scroll_trace.py "$trace"
else
    echo "No frame trace. Close any existing viewer for this domain before testing."
fi
