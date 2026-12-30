#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Setup utility navigation and nine-language layout, without Cubase or user files.
set -euo pipefail
BUILD="${1:-build}"
OUT="${2:-$BUILD/companion/snapshots}"
mkdir -p "$OUT"
"$BUILD/companion/Cubase MCP.app/Contents/MacOS/Cubase MCP" --snapshot "$OUT"
for lang in en de fr es it pt ja zh ru; do
    for page in assistants updates troubleshooting; do
        for theme in "" "-dark"; do test -s "$OUT/settings-$page-$lang$theme.png"; done
    done
    test -s "$OUT/setup-$lang.png"
done
for label in Assistants Updates Troubleshooting; do grep -qx "AXButton: $label" "$OUT/settings-assistants-en.ax.txt"; done
if grep -Eq 'AXButton: (Permissions|References)' "$OUT/settings-assistants-en.ax.txt"; then exit 1; fi
echo "Setup, updates and diagnostics: nine languages and accessibility checked ($OUT)"
