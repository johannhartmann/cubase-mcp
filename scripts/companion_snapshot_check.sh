#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Johann-Peter Hartmann
#
# Renders the menu bar, the windows and the settings in simulated states (no Cubase), in nine languages, and
# checks what VoiceOver reads on the switches (#39): their words, not the symbols' descriptions.
#   scripts/companion_snapshot_check.sh [build-dir] [out-dir]
set -euo pipefail
BUILD="${1:-build}"
OUT="${2:-$BUILD/companion/snapshots}"
rm -rf "$OUT"
"$BUILD/companion/Cubase MCP.app/Contents/MacOS/Cubase MCP" --snapshot "$OUT"
fail=0
need() { grep -qx "$2" "$OUT/$1" || { echo "FAIL $1: VoiceOver does not read '$2'"; fail=1; }; }
for t in Assistants Permissions References Updates Troubleshooting; do need settings-permissions.ax.txt "AXButton: $t"; done
for t in Assistenten Berechtigungen Referenzen Updates Fehlersuche; do need settings-permissions-de.ax.txt "AXButton: $t"; done
for png in menu-closed menu-inactive menu-failed menu-noproject menu-ready menu-ready-dark menu-paused menu-noassistant \
           guide guide-de settings-permissions-dark settings-permissions-de-dark revert setup-start setup-done audition revert-long revert-short menu-ready-de \
           settings-assistants settings-permissions settings-references settings-updates settings-troubleshooting settings-permissions-de; do
  [ -s "$OUT/$png.png" ] || { echo "FAIL $png.png was not rendered"; fail=1; }
done
for lang in fr es it pt ja zh ru; do
    [ -s "$OUT/settings-permissions-$lang.png" ] || { echo "FAIL missing $lang"; fail=1; }
done
for lang in "" "-de"; do
    need "settings-troubleshooting$lang.ax.txt" "AXButton: Updates"
    if grep -Eq '127\.0\.0\.1|stdio bridge|63 tools' "$OUT/settings-troubleshooting$lang.ax.txt"; then
        echo "FAIL technical detail exposed on first open"; fail=1
    fi
done
[ $fail = 0 ] && echo "snapshot files generated and accessibility labels checked ($OUT)"
exit $fail
