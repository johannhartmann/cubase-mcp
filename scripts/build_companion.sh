#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Johann-Peter Hartmann
#
# Builds the optional menu bar companion with swiftc alone (the Command Line Tools are enough; no Xcode project):
#   <build>/companion/Cubase MCP.app          the app (ad-hoc signed; package_release.sh signs it for release)
#   <build>/companion/companion-core-test     tests of everything that needs no screen
#   <build>/companion/companion-player-test   the Auditions player, silent (needs an audio output; not in CI)
#
#   scripts/build_companion.sh [build-dir]
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${1:-$ROOT/build}"
OUT="$BUILD/companion"
SRC="$ROOT/companion/Sources"
VERSION="$(sed -n 's/^project(CubaseMCP VERSION \([0-9.]*\).*/\1/p' "$ROOT/CMakeLists.txt")"
TARGET="arm64-apple-macosx14.0"
FLAGS=(-O -target "$TARGET" -swift-version 5)
mkdir -p "$OUT/mod"

# the core: a static library and its module
swiftc "${FLAGS[@]}" -parse-as-library -module-name CompanionCore -emit-library -static -emit-module \
    -emit-module-path "$OUT/mod/CompanionCore.swiftmodule" -o "$OUT/mod/libCompanionCore.a" "$SRC"/CompanionCore/*.swift

swiftc "${FLAGS[@]}" -I "$OUT/mod" -L "$OUT/mod" -lCompanionCore -o "$OUT/companion-core-test" "$SRC"/companion-core-test/*.swift
# against a running Cubase with an empty scratch project (not part of CI)
swiftc "${FLAGS[@]}" -I "$OUT/mod" -L "$OUT/mod" -lCompanionCore -o "$OUT/companion-live-test" "$ROOT/companion/Tests/companion_live_test.swift"
# the Auditions player without a screen, silent; needs an audio output device (not part of CI)
swiftc "${FLAGS[@]}" -parse-as-library -I "$OUT/mod" -L "$OUT/mod" -lCompanionCore -o "$OUT/companion-player-test" \
    "$ROOT/companion/Tests/companion_player_test.swift" "$SRC/CubaseMCPCompanion/TakesPlayer.swift" "$SRC/CubaseMCPCompanion/FilePlayback.swift"

APP="$OUT/Cubase MCP.app"
rm -rf "$APP"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources"
swiftc "${FLAGS[@]}" -parse-as-library -I "$OUT/mod" -L "$OUT/mod" -lCompanionCore \
    -D "COMPANION_VERSION_${VERSION//./_}" -o "$APP/Contents/MacOS/Cubase MCP" "$SRC"/CubaseMCPCompanion/*.swift
sed "s/@VERSION@/$VERSION/g" "$ROOT/companion/Info.plist.in" > "$APP/Contents/Info.plist"
# the icon and the menu bar symbol (a template: macOS colors it for light and dark menu bars)
cp "$ROOT/packaging/ui-languages.json" "$ROOT/packaging/pkg-scripts/migrate-display-name.pl" "$ROOT/site/project.jpg" "$ROOT/site/extensions.jpg" "$APP/Contents/Resources/"
cp "$ROOT/packaging/icons/Cubase-MCP.icns" "$ROOT/packaging/icons/MenuBar.png" "$ROOT/packaging/icons/MenuBar@2x.png" "$APP/Contents/Resources/"
# its license texts (#45): no third-party code in the app; package_release.sh stages the same set
mkdir -p "$APP/Contents/Resources/licenses"
cp "$ROOT/LICENSE" "$ROOT/NOTICE" "$ROOT/packaging/licenses/COMPONENTS.txt" "$APP/Contents/Resources/licenses/"
# Settings > Assistants: "Connect" and the assistant list run the same script as the installer's choice
install -m 755 "$ROOT/packaging/pkg-scripts/connect-clients" "$APP/Contents/Resources/connect-clients"
codesign --force --sign - "$APP" >/dev/null 2>&1
echo "$APP"
