#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail
out="$1"
mkdir -p "$out"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
clang++ -std=c++17 -fobjc-arc -framework AppKit -Ithird_party/vst3sdk tests/settings_editor_test.mm -o "$tmp/editor"
unset CUBASE_MCP_ACCESS
for language in de en fr es it pt ja zh ru; do
    HOME="$tmp" "$tmp/editor" "${2:-build}/VST3/Release/CubaseMCP.vst3/Contents/MacOS/CubaseMCP" "$out" -AppleLanguages "($language)"
done
