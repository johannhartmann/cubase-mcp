#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Johann-Peter Hartmann
#
# Renders every companion page in simulated states (no Cubase) and checks what VoiceOver reads on them (#39):
# the page switcher names the pages, not the symbols' descriptions.
#   scripts/companion_snapshot_check.sh [build-dir] [out-dir]
set -euo pipefail
BUILD="${1:-build}"
OUT="${2:-$BUILD/companion/snapshots}"
rm -rf "$OUT"
"$BUILD/companion/Cubase MCP.app/Contents/MacOS/Cubase MCP" --snapshot "$OUT"
fail=0
for f in "$OUT"/page-listen.ax.txt "$OUT"/listen-long.ax.txt; do
  for p in Overview Setup Activity Listen Auditions Access Connect Updates; do
    grep -qx "AXRadioButton: $p" "$f" || { echo "FAIL $(basename "$f"): the page switcher does not read '$p'"; fail=1; }
  done
done
for png in page-listen listen-long revert-long revert-short; do
  [ -s "$OUT/$png.png" ] || { echo "FAIL $png.png was not rendered"; fail=1; }
done
[ $fail = 0 ] && echo "companion snapshots: ok ($OUT)"
exit $fail
