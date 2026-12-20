#!/usr/bin/env bash
set -euo pipefail

root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
trace=$(mktemp "$root/build/scroll-${VQT_FRAME_PACING:-1}-XXXXXX.log")
printf 'Scroll trace saved to %s\n' "$trace"
VQT_FRAME_TRACE=1 "$root/build/virt-viewer-qt" "$@" 2>&1 |
    awk -v tracefile="$trace" '/^vqt-frame / { print > tracefile; next } { print; fflush() }'
if [[ -s $trace ]]; then
    python3 "$root/tools/scroll_trace.py" "$trace"
else
    echo "No frame trace. Close any existing viewer for this domain before testing."
fi
