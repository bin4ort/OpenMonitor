#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
# SPDX-FileCopyrightText: 2026 OpenMonitor contributors
#
# burst_capture.sh - time-boxed screenshot bursts for graph QA (issue #17).
#
# Usage: burst_capture.sh SERIAL [DURATION_S [INTERVAL_S]]
#   DURATION_S default 30, INTERVAL_S default 1.5
#
# Output: $OM_BURST_OUT (default ./qa-out/burst-<timestamp>/) containing
#   shot-NNN.png frames + manifest.tsv (index, epoch, rel_s, file).
#
# The script deliberately does NOT generate load: bracket it with external
# load if desired (e.g. scripts/load_gen.sh start / stop around the burst).
# Fresh app launch is the simplest motion source: the history ring grows
# from zero, so the index domain stretches every second.
set -euo pipefail

SERIAL="${1:?usage: burst_capture.sh SERIAL [DURATION_S [INTERVAL_S]]}"
DUR="${2:-30}"
INT="${3:-1.5}"
OUT="${OM_BURST_OUT:-./qa-out/burst-$(date +%Y%m%d-%H%M%S)}"

mkdir -p "$OUT"
MANIFEST="$OUT/manifest.tsv"
printf 'index\tepoch\trel_s\tfile\n' > "$MANIFEST"

echo "burst: serial=$SERIAL duration=${DUR}s interval=${INT}s out=$OUT"
start=$(date +%s)
end=$((start + DUR))
i=0
while [ "$(date +%s)" -lt "$end" ]; do
    f=$(printf 'shot-%03d.png' "$i")
    if adb -s "$SERIAL" exec-out screencap -p > "$OUT/$f" 2>/dev/null && [ -s "$OUT/$f" ]; then
        now=$(date +%s)
        printf '%d\t%s\t%s\t%s\n' "$i" "$now" "$((now - start))" "$f" >> "$MANIFEST"
        i=$((i + 1))
    else
        echo "warn: capture failed at index $i" >&2
    fi
    sleep "$INT"
done
echo "done: $i frames in $OUT"