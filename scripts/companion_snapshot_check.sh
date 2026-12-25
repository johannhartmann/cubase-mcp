#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Johann-Peter Hartmann
#
# Renders the menu bar, the windows and the settings in simulated states (no Cubase), in English and German, and
# checks what VoiceOver reads on the switches (#39): their words, not the symbols' descriptions.
#   scripts/companion_snapshot_check.sh [build-dir] [out-dir]
set -euo pipefail
BUILD="${1:-build}"
OUT="${2:-$BUILD/companion/snapshots}"
rm -rf "$OUT"
"$BUILD/companion/Cubase MCP.app/Contents/MacOS/Cubase MCP" --snapshot "$OUT"
fail=0
need() { grep -qx "$2" "$OUT/$1" || { echo "FAIL $1: VoiceOver does not read '$2'"; fail=1; }; }
for t in Assistants Permissions References Updates Troubleshooting; do need settings-permissions.ax.txt "AXRadioButton: $t"; done
for t in Assistenten Berechtigungen Referenzen Updates Fehlersuche; do need settings-permissions-de.ax.txt "AXRadioButton: $t"; done
need listen.ax.txt "AXRadioButton: Before"; need listen.ax.txt "AXRadioButton: After"
need listen-de.ax.txt "AXRadioButton: Vorher"; need listen-de.ax.txt "AXRadioButton: Nachher"
for png in menu-closed menu-inactive menu-failed menu-noproject menu-ready menu-ready-dark menu-paused menu-noassistant \
           menu-before-kept listen revert setup-start setup-done audition revert-long revert-short menu-ready-de listen-de \
           settings-assistants settings-permissions settings-references settings-updates settings-troubleshooting settings-permissions-de; do
  [ -s "$OUT/$png.png" ] || { echo "FAIL $png.png was not rendered"; fail=1; }
done
[ $fail = 0 ] && echo "snapshot files generated and accessibility labels checked ($OUT)"
exit $fail
