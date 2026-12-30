#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Johann-Peter Hartmann
#
# Checks the release files in dist/ before they are published:
#   checksums, zip contents, code signatures, versions (bundle, bridge, .mcpb manifest, server.json),
#   the .mcpb entry point and the checksum server.json gives for the .mcpb, and the license texts every part must
#   carry (present and not empty: LICENSE, NOTICE and the third-party texts of what it contains, see
#   packaging/licenses/COMPONENTS.txt), also in the .pkg payload when there is a .pkg.
#
#   scripts/verify_release.sh [dist-dir] [--signed]
#
# The .pkg must install exactly where it says (no relocation), allow an older version over a newer one (rollback) and
# carry the postinstall script that moves per-user copies aside.
# --signed also requires Developer ID signatures, a stapled notarization ticket on the extension, a Gatekeeper
# assessment that accepts it, and a signed, notarized .pkg. Exits non-zero on the first failed check.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DIST="$ROOT/dist"
SIGNED=0
for a in "$@"; do
    case "$a" in
    --signed) SIGNED=1 ;;
    *) DIST="$a" ;;
    esac
done
VERSION="$(sed -n 's/^project(CubaseMCP VERSION \([0-9.]*\).*/\1/p' "$ROOT/CMakeLists.txt")"
FAILS=0
ok() { echo "ok    $*"; }
fail() { echo "FAIL  $*"; FAILS=$((FAILS + 1)); }
check() { # check "label" command...  (the command's output is shown when it fails)
    local label="$1" out; shift
    if out="$("$@" 2>&1)"; then ok "$label"; else fail "$label"; [ -z "$out" ] || printf '%s\n' "$out" | sed 's/^/      /' | tail -20; fi
}

echo "Verifying $DIST for version $VERSION"
for f in CubaseMCP-macos-arm64.zip cubase-mcp.mcpb cubase-mcp-plugin.zip install.sh server.json SHA256SUMS; do
    check "$f present" test -s "$DIST/$f"
done
[ "$FAILS" = 0 ] || exit 1

(cd "$DIST" && shasum -a 256 -c SHA256SUMS >/dev/null 2>&1) && ok "SHA256SUMS match" || fail "SHA256SUMS match"
for f in CubaseMCP-macos-arm64.zip cubase-mcp.mcpb cubase-mcp-plugin.zip install.sh; do
    check "SHA256SUMS lists $f" grep -q " $f\$" "$DIST/SHA256SUMS"
done
check "install.sh is valid bash" bash -n "$DIST/install.sh"

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

# license texts (#45): every text a part needs, present and not empty
EXT_TEXTS="LICENSE NOTICE COMPONENTS.txt nlohmann-json-LICENSE.MIT vst3sdk-LICENSE.txt"
BRIDGE_TEXTS="LICENSE NOTICE COMPONENTS.txt nlohmann-json-LICENSE.MIT"
APP_TEXTS="LICENSE NOTICE COMPONENTS.txt"
texts() { # texts "label" DIR names...
    local label="$1" dir="$2" missing="" f; shift 2
    for f in "$@"; do [ -s "$dir/$f" ] || missing="$missing $f"; done
    if [ -z "$missing" ]; then ok "$label: license texts ($*)"; else fail "$label: license texts missing or empty:$missing (in $dir)"; fi
}

# zip
mkdir "$WORK/zip"
ditto -x -k "$DIST/CubaseMCP-macos-arm64.zip" "$WORK/zip"
VST3="$WORK/zip/CubaseMCP.vst3"
BRIDGE="$WORK/zip/cubase-mcp-stdio"
check "zip: extension binary" test -f "$VST3/Contents/MacOS/CubaseMCP"
check "zip: bridge executable" test -x "$BRIDGE"
check "zip: LICENSE and NOTICE" test -s "$WORK/zip/LICENSE" -a -s "$WORK/zip/NOTICE"
texts "zip (bridge and extension)" "$WORK/zip/licenses" $EXT_TEXTS
texts "extension bundle" "$VST3/Contents/Resources/licenses" $EXT_TEXTS
check "zip: no __MACOSX entries" bash -c "! unzip -l '$DIST/CubaseMCP-macos-arm64.zip' | grep -q __MACOSX"
check "extension is arm64" bash -c "lipo -archs '$VST3/Contents/MacOS/CubaseMCP' | grep -qw arm64"
check "bridge is arm64" bash -c "lipo -archs '$BRIDGE' | grep -qw arm64"
# Cubase 16 runs on macOS 15 and later: a binary built for a newer minimum would not load there
minos () { otool -l "$1" | awk '/LC_BUILD_VERSION/{f=1} f&&/minos/{print $2; exit}'; }
loads_on_15 () { m="$(minos "$1")"; [ -n "$m" ] && [ "$(printf '%s\n15.0\n' "$m" | sort -V | tail -1)" = "15.0" ]; }
check "extension loads on macOS 15 (minos $(minos "$VST3/Contents/MacOS/CubaseMCP"))" loads_on_15 "$VST3/Contents/MacOS/CubaseMCP"
check "bridge runs on macOS 15 (minos $(minos "$BRIDGE"))" loads_on_15 "$BRIDGE"
PLIST="$(/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' "$VST3/Contents/Info.plist" 2>/dev/null || true)"
[ "$PLIST" = "$VERSION" ] && ok "bundle version $PLIST" || fail "bundle version '$PLIST' != $VERSION"
BV="$("$BRIDGE" --version 2>/dev/null || true)"
[ "$BV" = "$VERSION" ] && ok "bridge version $BV" || fail "bridge version '$BV' != $VERSION"
check "extension signature valid" codesign --verify --deep --strict "$VST3"
check "bridge signature valid" codesign --verify --strict "$BRIDGE"
APP="$WORK/zip/Cubase MCP.app"
if [ -d "$APP" ]; then
    AV="$(/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' "$APP/Contents/Info.plist" 2>/dev/null || true)"
    [ "$AV" = "$VERSION" ] && ok "companion version $AV" || fail "companion version '$AV' != $VERSION"
    check "companion is arm64" bash -c "lipo -archs '$APP/Contents/MacOS/Cubase MCP' | grep -qw arm64"
    check "companion runs on macOS 15" loads_on_15 "$APP/Contents/MacOS/Cubase MCP"
    check "companion signature valid" codesign --verify --deep --strict "$APP"
    check "companion is an on-demand window (LSUIElement)" bash -c "/usr/libexec/PlistBuddy -c 'Print :LSUIElement' '$APP/Contents/Info.plist' | grep -q false"
    check "companion carries the MCP bundle" cmp "$APP/Contents/Resources/cubase-mcp.mcpb" "$DIST/cubase-mcp.mcpb"
    texts "companion" "$APP/Contents/Resources/licenses" $APP_TEXTS
    mkdir "$WORK/embedded"
    unzip -q "$APP/Contents/Resources/cubase-mcp.mcpb" -d "$WORK/embedded"
    texts "embedded MCP bundle" "$WORK/embedded" LICENSE NOTICE
    texts "embedded MCP bundle" "$WORK/embedded/licenses" $BRIDGE_TEXTS
else
    echo "note: no companion app in the zip"
fi

# the plugin package: complete, this version, and the same skills as in the extension (install.sh --skills)
mkdir "$WORK/plugin"
unzip -q "$DIST/cubase-mcp-plugin.zip" -d "$WORK/plugin"
for f in plugin.json mcp_config.json .mcp.json .claude-plugin/plugin.json .claude-plugin/marketplace.json \
    .agents/plugins/marketplace.json gemini-extension.json assets/logo.png assets/logo-dark.svg README.md LICENSE NOTICE; do
    check "plugin: $f" test -s "$WORK/plugin/$f"
done
check "plugin version $VERSION" grep -q "\"version\": \"$VERSION\"" "$WORK/plugin/plugin.json"
check "plugin: has the skills, the same as the extension" bash -c "test -s '$WORK/plugin/skills/cubase-listening/SKILL.md' && diff -r '$WORK/plugin/skills' '$VST3/Contents/Resources/skills'"

# .mcpb
mkdir "$WORK/mcpb"
unzip -q "$DIST/cubase-mcp.mcpb" -d "$WORK/mcpb"
python3 - "$WORK/mcpb" "$VERSION" <<'EOF' && ok "mcpb manifest (version, entry point, command, port)" || fail "mcpb manifest"
import json, os, sys
d, v = sys.argv[1], sys.argv[2]
m = json.load(open(os.path.join(d, "manifest.json")))
assert m["version"] == v, ("version", m["version"])
assert m["manifest_version"] == "0.3"
assert m["name"] == "cubase-mcp" and m["display_name"] == "MCP for Cubase"
s = m["server"]
assert s["type"] == "binary"
entry = os.path.join(d, s["entry_point"])
assert os.path.isfile(entry) and os.access(entry, os.X_OK), entry
assert s["mcp_config"]["command"] == "${__dirname}/" + s["entry_point"]
assert "port" in m.get("user_config", {})
EOF
texts "mcpb" "$WORK/mcpb" LICENSE NOTICE
texts "mcpb" "$WORK/mcpb/licenses" $BRIDGE_TEXTS
MB="$("$WORK/mcpb/server/cubase-mcp-stdio" --version 2>/dev/null || true)"
[ "$MB" = "$VERSION" ] && ok "mcpb bridge version $MB" || fail "mcpb bridge version '$MB' != $VERSION"
check "mcpb bridge identical to zip bridge" cmp "$BRIDGE" "$WORK/mcpb/server/cubase-mcp-stdio"

# server.json
MCPB_SHA="$(shasum -a 256 "$DIST/cubase-mcp.mcpb" | awk '{print $1}')"
python3 - "$DIST/server.json" "$VERSION" "$MCPB_SHA" <<'EOF' && ok "server.json (name, version, mcpb URL and checksum)" || fail "server.json"
import json, sys
s = json.load(open(sys.argv[1])); v, sha = sys.argv[2], sys.argv[3]
assert s["name"] == "io.github.johannhartmann/cubase-mcp"
assert s["title"] == "MCP for Cubase"
assert s["version"] == v
assert len(s["description"]) <= 100
assert "@" not in json.dumps(s), "unreplaced placeholder"
(p,) = s["packages"]
assert p["registryType"] == "mcpb" and p["transport"]["type"] == "stdio"
assert p["version"] == v
assert p["identifier"] == f"https://github.com/johannhartmann/cubase-mcp/releases/download/v{v}/cubase-mcp.mcpb", p["identifier"]
assert p["fileSha256"] == sha, "fileSha256 does not match cubase-mcp.mcpb"
EOF

# the .pkg payload (only built with a Developer ID Installer certificate)
if [ -f "$DIST/CubaseMCP-macos-arm64.pkg" ]; then
    if pkgutil --expand-full "$DIST/CubaseMCP-macos-arm64.pkg" "$WORK/pkg" >/dev/null 2>&1; then
        CORE_PKG="$(find "$WORK/pkg" -maxdepth 1 -name 'core.pkg' | head -1)"
        APP_PKG="$(find "$WORK/pkg" -maxdepth 1 -name 'companion.pkg' | head -1)"
        check "pkg: a core component (extension and bridge)" test -d "$CORE_PKG/Payload"
        texts "pkg: extension" "$CORE_PKG/Payload/Library/Audio/Plug-Ins/VST3/CubaseMCP.vst3/Contents/Resources/licenses" $EXT_TEXTS
        texts "pkg: bridge" "$CORE_PKG/Payload/Library/Application Support/cubase-mcp/licenses" $BRIDGE_TEXTS
        check "pkg: the core component carries no companion" test ! -e "$CORE_PKG/Payload/Applications"
        if [ -d "$WORK/zip/Cubase MCP.app" ]; then
            check "pkg: a companion component" test -d "$APP_PKG/Payload/Applications/Cubase MCP.app"
            texts "pkg: companion" "$APP_PKG/Payload/Applications/Cubase MCP.app/Contents/Resources/licenses" $APP_TEXTS
        fi
        # the choices: the core is always installed, the companion is selected by default, connecting all assistants is opt-in
        # and can be deselected
        choices() { python3 - "$WORK/pkg/Distribution" "$1" <<'PY'
import sys, xml.etree.ElementTree as ET
r = ET.parse(sys.argv[1]).getroot()
c = {e.get("id"): e for e in r.findall("choice")}
opts = r.find("options")
if sys.argv[2] == "core":
    sys.exit(0 if "core" in c and c["core"].get("enabled") == "false" and c["core"].get("selected") == "true" else 1)
if sys.argv[2] in ("companion", "connect"):
    e = c.get(sys.argv[2])
    sys.exit(0 if e is not None and e.get("enabled") in (None, "true") and e.get("start_selected") == ("false" if sys.argv[2] == "connect" else "true")
             and opts is not None and opts.get("customize") == "allow" else 1)
PY
        }
        check "pkg: the extension and bridge cannot be deselected" choices core
        if [ -d "$WORK/zip/Cubase MCP.app" ]; then
            check "pkg: the companion is selected by default and can be deselected (Customize)" choices companion
        fi
        check "pkg: connecting all installed assistants requires selection" choices connect
        CONNECT_PKG="$(find "$WORK/pkg" -maxdepth 1 -name 'connect.pkg' | head -1)"
        check "pkg connect: no files, only its postinstall and connect-clients" bash -c "test ! -e '$CONNECT_PKG/Payload/Library' && test -x '$CONNECT_PKG/Scripts/postinstall' && test -x '$CONNECT_PKG/Scripts/connect-clients' && test \"\$(cat '$CONNECT_PKG/Scripts/component')\" = connect"
        check "pkg: display name migration is included" test -s "$CORE_PKG/Scripts/migrate-display-name.pl"
        for lang in en de; do
            for file in Localizable.strings welcome.html finish.html; do
                check "pkg: $lang $file" test -s "$WORK/pkg/Resources/$lang.lproj/$file"
                if [[ "$file" == *.html ]]; then
                    check "pkg: $lang $file embeds logo" grep -q 'data:image/png;base64,iVBOR' "$WORK/pkg/Resources/$lang.lproj/$file"
                fi
            done
        done
        check "pkg: connect-clients and the uninstaller are installed" bash -c "test -x '$CORE_PKG/Payload/Library/Application Support/cubase-mcp/connect-clients' && test -x '$CORE_PKG/Payload/Library/Application Support/cubase-mcp/uninstall'"
        check "pkg: the core is installed before connecting (connect-clients is there)" python3 -c "
import sys, xml.etree.ElementTree as ET
o = [l.get('choice') for l in ET.parse(sys.argv[1]).getroot().findall('choices-outline/line')]
sys.exit(0 if o.index('core') < o.index('connect') else 1)" "$WORK/pkg/Distribution"
        # installed where the package says (a relocatable bundle would update a copy elsewhere, e.g. ~/Applications);
        # an older version installs over a newer one (rollback with the earlier release's .pkg)
        pkginfo() { python3 - "$2" "$1" <<'PY'
import sys, xml.etree.ElementTree as ET
r = ET.parse(sys.argv[1]).getroot()
what = sys.argv[2]
if what == "relocate":
    sys.exit(1 if r.findall("relocate/bundle") else 0)
if what == "version":
    sys.exit(1 if r.findall("bundle-version/bundle") else 0)
if what == "ids":
    sys.exit(1 if any(not b.get("id") for b in r.findall("bundle")) else 0)
PY
        }
        for c in "$CORE_PKG" ${APP_PKG:+"$APP_PKG"}; do
            n="$(basename "$c" .pkg)"
            check "pkg $n: no bundle is relocated" pkginfo relocate "$c/PackageInfo"
            check "pkg $n: no bundle version check (rollback)" pkginfo version "$c/PackageInfo"
            check "pkg $n: every bundle has an identifier" pkginfo ids "$c/PackageInfo"
            check "pkg $n: its postinstall moves per-user copies aside, for its own part" bash -c "test -x '$c/Scripts/postinstall' && test \"\$(cat '$c/Scripts/component')\" = '$n'"
        done
    else
        fail "pkg: payload could not be expanded"
    fi
fi

if [ "$SIGNED" = 1 ]; then
    check "extension: Developer ID signature" bash -c "codesign -dvv '$VST3' 2>&1 | grep -q 'Authority=Developer ID Application'"
    check "bridge: Developer ID signature" bash -c "codesign -dvv '$BRIDGE' 2>&1 | grep -q 'Authority=Developer ID Application'"
    check "extension: hardened runtime" bash -c "codesign -dvv '$VST3' 2>&1 | grep -q 'flags=.*runtime'"
    check "extension: notarization ticket stapled" xcrun stapler validate "$VST3"
    check "extension: Gatekeeper accepts it" spctl --assess --type install -v "$VST3"
    PKG="$DIST/CubaseMCP-macos-arm64.pkg"
    check "pkg present" test -s "$PKG"
    check "pkg: Developer ID Installer signature" bash -c "pkgutil --check-signature '$PKG' | grep -q 'Developer ID Installer'"
    check "pkg: notarization ticket stapled" xcrun stapler validate "$PKG"
    check "pkg: Gatekeeper accepts it" spctl --assess --type install -v "$PKG"
fi

echo
if [ "$FAILS" = 0 ]; then echo "release files OK"; else echo "$FAILS check(s) failed"; exit 1; fi
