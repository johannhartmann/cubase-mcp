#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Johann-Peter Hartmann
#
# Builds the release files from a finished build into dist/:
#   CubaseMCP-macos-arm64.zip   CubaseMCP.vst3 + cubase-mcp-stdio + Cubase MCP.app + LICENSE/NOTICE + licenses/ (used by install.sh)
#   CubaseMCP-macos-arm64.pkg   macOS installer (only when signed with a Developer ID Installer certificate)
#   cubase-mcp.mcpb             MCP bundle for Claude Desktop and other MCPB clients (the stdio bridge)
#   cubase-mcp-plugin.zip       the Agent Skills and the server entry as a plugin (scripts/build_plugin.py); the same
#                               files go to github.com/johannhartmann/cubase-mcp-plugin (scripts/publish_plugin.sh)
#   install.sh                  the installer script
#   server.json                 MCP Registry entry for this version
#   SHA256SUMS
#
#   scripts/package_release.sh [build-dir]
#
# Signing and notarization are used when their variables are set, otherwise the files keep the ad-hoc signature
# of the build:
#   CODESIGN_IDENTITY    "Developer ID Application: Name (TEAMID)"   signs bridge and extension (hardened runtime)
#   INSTALLER_IDENTITY   "Developer ID Installer: Name (TEAMID)"     builds and signs the .pkg
#   Notarization, one of:
#     NOTARY_PROFILE                                   keychain profile (xcrun notarytool store-credentials)
#     NOTARY_KEY_PATH + NOTARY_KEY_ID + NOTARY_ISSUER  App Store Connect API key (.p8)
#     APPLE_ID + APPLE_TEAM_ID + APPLE_APP_PASSWORD    Apple ID with an app-specific password
#   REQUIRE_NOTARIZATION=1   fail unless everything is signed and notarized (set by the release workflow when it
#                            has a certificate): a failed or missing notarization never yields a public release
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${1:-$ROOT/build}"
DIST="$ROOT/dist"
VST3="$BUILD/VST3/Release/CubaseMCP.vst3"
BRIDGE="$BUILD/bin/Release/cubase-mcp-stdio"
VERSION="$(sed -n 's/^project(CubaseMCP VERSION \([0-9.]*\).*/\1/p' "$ROOT/CMakeLists.txt")"

[ -n "$VERSION" ] || { echo "no version in CMakeLists.txt" >&2; exit 1; }
[ -d "$VST3" ] || { echo "missing $VST3 (build first)" >&2; exit 1; }
[ -x "$BRIDGE" ] || { echo "missing $BRIDGE (build first)" >&2; exit 1; }
PLIST_VERSION="$(/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' "$VST3/Contents/Info.plist")"
[ "$PLIST_VERSION" = "$VERSION" ] || { echo "bundle version $PLIST_VERSION != $VERSION (rebuild)" >&2; exit 1; }
[ "$("$BRIDGE" --version)" = "$VERSION" ] || { echo "bridge version != $VERSION (rebuild)" >&2; exit 1; }

have_notary() { [ -n "${NOTARY_PROFILE:-}${NOTARY_KEY_PATH:-}${APPLE_ID:-}" ]; }
die() { echo "error: $*" >&2; exit 1; }
if [ "${REQUIRE_NOTARIZATION:-0}" = 1 ]; then
    [ -n "${CODESIGN_IDENTITY:-}" ] || die "REQUIRE_NOTARIZATION: CODESIGN_IDENTITY not set"
    [ -n "${INSTALLER_IDENTITY:-}" ] || die "REQUIRE_NOTARIZATION: INSTALLER_IDENTITY not set"
    have_notary || die "REQUIRE_NOTARIZATION: no notarization credentials"
fi

# license texts (#45): the project's and the third-party texts of what each part contains (packaging/licenses/COMPONENTS.txt)
JSON_LICENSE="$ROOT/third_party/nlohmann/LICENSE.MIT"       # JSON for Modern C++ v3.11.3, upstream LICENSE.MIT
VST3_LICENSE="$ROOT/third_party/vst3sdk/LICENSE.txt"        # VST 3 SDK at the pinned submodule commit
COMPONENTS="$ROOT/packaging/licenses/COMPONENTS.txt"
for f in "$ROOT/LICENSE" "$ROOT/NOTICE" "$JSON_LICENSE" "$VST3_LICENSE" "$COMPONENTS"; do
    [ -s "$f" ] || { echo "missing or empty license text $f" >&2; exit 1; }
done
stage_licenses() { # stage_licenses DIR extension|bridge|app : the texts that apply to that part
    mkdir -p "$1"
    cp "$ROOT/LICENSE" "$ROOT/NOTICE" "$COMPONENTS" "$1/"
    case "$2" in
    extension) cp "$JSON_LICENSE" "$1/nlohmann-json-LICENSE.MIT"; cp "$VST3_LICENSE" "$1/vst3sdk-LICENSE.txt" ;;
    bridge) cp "$JSON_LICENSE" "$1/nlohmann-json-LICENSE.MIT" ;;
    app) ;;
    esac
}

echo "Packaging MCP for Cubase $VERSION"
rm -rf "$DIST"
mkdir -p "$DIST"
STAGE="$(mktemp -d)"
trap 'rm -rf "$STAGE"' EXIT
mkdir -p "$STAGE/zip"
ditto "$VST3" "$STAGE/zip/CubaseMCP.vst3"
ditto "$BRIDGE" "$STAGE/zip/cubase-mcp-stdio"
cp "$ROOT/LICENSE" "$ROOT/NOTICE" "$ROOT/packaging/pkg-scripts/select-tracks.xml" "$STAGE/zip/"
# the Agent Skills inside the bundle: install.sh --skills links clients to them, and they change with every update
python3 "$ROOT/scripts/build_plugin.py" "$STAGE/plugin"
ditto "$STAGE/plugin/skills" "$STAGE/zip/CubaseMCP.vst3/Contents/Resources/skills"
(cd "$STAGE/plugin" && zip -q -X -r "$DIST/cubase-mcp-plugin.zip" .)
# before signing: the extension carries its texts inside the bundle (also what the .pkg installs)
stage_licenses "$STAGE/zip/CubaseMCP.vst3/Contents/Resources/licenses" extension
# next to the bare bridge (install.sh copies them to ~/Library/Application Support/cubase-mcp/licenses)
stage_licenses "$STAGE/zip/licenses" extension

notarize() { # notarize one file (zip or pkg) and wait for the verdict; fails unless Apple accepts it
    local file="$1" auth=() out id
    if [ -n "${NOTARY_PROFILE:-}" ]; then
        auth=(--keychain-profile "$NOTARY_PROFILE")
    elif [ -n "${NOTARY_KEY_PATH:-}" ]; then
        auth=(--key "$NOTARY_KEY_PATH" --key-id "$NOTARY_KEY_ID" --issuer "$NOTARY_ISSUER")
    elif [ -n "${APPLE_ID:-}" ]; then
        auth=(--apple-id "$APPLE_ID" --team-id "$APPLE_TEAM_ID" --password "$APPLE_APP_PASSWORD")
    else
        return 1
    fi
    echo "Notarizing $(basename "$file") ..."
    out="$(xcrun notarytool submit "$file" "${auth[@]}" --wait --timeout 30m --output-format json)" || true
    echo "$out"
    if ! echo "$out" | grep -q '"status" *: *"Accepted"'; then
        id="$(echo "$out" | sed -n 's/.*"id" *: *"\([^"]*\)".*/\1/p' | head -1)"
        [ -n "$id" ] && xcrun notarytool log "$id" "${auth[@]}" || true
        die "notarization of $(basename "$file") was not accepted"
    fi
}

NOTARIZED=0
if [ -z "${CODESIGN_IDENTITY:-}" ]; then
    # ad-hoc, but as a whole bundle: whether the build sealed the bundle depends on the toolchain (on the GitHub
    # runner only the linker signed the binary, and the bundle failed codesign --verify: "code has no resources
    # but signature indicates they must be present")
    codesign --force --sign - "$STAGE/zip/CubaseMCP.vst3"
    codesign --force --sign - "$STAGE/zip/cubase-mcp-stdio"
    codesign --verify --strict "$STAGE/zip/CubaseMCP.vst3"
fi
if [ -n "${CODESIGN_IDENTITY:-}" ]; then
    echo "Signing with $CODESIGN_IDENTITY"
    codesign --force --timestamp --options runtime --sign "$CODESIGN_IDENTITY" "$STAGE/zip/cubase-mcp-stdio"
    codesign --force --timestamp --options runtime --sign "$CODESIGN_IDENTITY" "$STAGE/zip/CubaseMCP.vst3"
    codesign --verify --strict --verbose=2 "$STAGE/zip/CubaseMCP.vst3"
    codesign --verify --strict --verbose=2 "$STAGE/zip/cubase-mcp-stdio"
    ditto -c -k --norsrc --noextattr --keepParent "$STAGE/zip/CubaseMCP.vst3" "$STAGE/notarize.zip"
    ditto -c -k --norsrc --noextattr "$STAGE/zip/cubase-mcp-stdio" "$STAGE/notarize-bridge.zip"
    if have_notary; then
        notarize "$STAGE/notarize.zip"
        notarize "$STAGE/notarize-bridge.zip"
        xcrun stapler staple "$STAGE/zip/CubaseMCP.vst3" # bare executables cannot be stapled; Gatekeeper asks online
        xcrun stapler validate "$STAGE/zip/CubaseMCP.vst3"
        NOTARIZED=1
    else
        echo "Not notarized (no notarization credentials set)"
    fi
else
    echo "Not signed with a Developer ID (CODESIGN_IDENTITY not set): ad-hoc signature of the build"
fi

# MCP bundle: manifest + bridge
mkdir -p "$STAGE/mcpb/server"
sed "s/@VERSION@/$VERSION/g" "$ROOT/packaging/mcpb/manifest.json.in" >"$STAGE/mcpb/manifest.json"
python3 -c "import json,sys; json.load(open(sys.argv[1]))" "$STAGE/mcpb/manifest.json"
ditto "$STAGE/zip/cubase-mcp-stdio" "$STAGE/mcpb/server/cubase-mcp-stdio"
cp "$ROOT/LICENSE" "$ROOT/NOTICE" "$ROOT/packaging/icons/icon.png" "$STAGE/mcpb/"
stage_licenses "$STAGE/mcpb/licenses" bridge
(cd "$STAGE/mcpb" && zip -q -X -r "$DIST/cubase-mcp.mcpb" manifest.json icon.png server LICENSE NOTICE licenses)

# the optional menu bar companion (scripts/build_companion.sh), with the MCP bundle inside for "Install in Claude Desktop"
APP_SRC="$BUILD/companion/Cubase MCP.app"
if [ -d "$APP_SRC" ]; then
    APP_VERSION="$(/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' "$APP_SRC/Contents/Info.plist")"
    [ "$APP_VERSION" = "$VERSION" ] || die "companion version $APP_VERSION != $VERSION (rebuild it)"
    ditto "$APP_SRC" "$STAGE/zip/Cubase MCP.app"
    cp "$DIST/cubase-mcp.mcpb" "$STAGE/zip/Cubase MCP.app/Contents/Resources/cubase-mcp.mcpb"
    rm -rf "$STAGE/zip/Cubase MCP.app/Contents/Resources/licenses"
    stage_licenses "$STAGE/zip/Cubase MCP.app/Contents/Resources/licenses" app
    if [ -n "${CODESIGN_IDENTITY:-}" ]; then
        codesign --force --timestamp --options runtime --sign "$CODESIGN_IDENTITY" "$STAGE/zip/Cubase MCP.app"
        codesign --verify --deep --strict --verbose=2 "$STAGE/zip/Cubase MCP.app"
        if [ "$NOTARIZED" = 1 ]; then
            ditto -c -k --norsrc --noextattr --keepParent "$STAGE/zip/Cubase MCP.app" "$STAGE/notarize-app.zip"
            notarize "$STAGE/notarize-app.zip"
            xcrun stapler staple "$STAGE/zip/Cubase MCP.app"
        fi
    else
        codesign --force --sign - "$STAGE/zip/Cubase MCP.app" # the bundle changed (the MCP bundle was added)
    fi
else
    echo "No companion app at $APP_SRC (scripts/build_companion.sh): the release has none"
    [ "${REQUIRE_COMPANION:-0}" = 1 ] && die "REQUIRE_COMPANION: companion app missing"
fi

# zip for install.sh and manual installs
(cd "$STAGE/zip" && ditto -c -k --norsrc --noextattr --noqtn . "$DIST/CubaseMCP-macos-arm64.zip")

# installer package (Developer ID Installer only: an unsigned package is blocked by Gatekeeper; UNSIGNED_PKG=1 builds
# one anyway, for the tests of its layout and install scripts, never for a release)
if [ -n "${INSTALLER_IDENTITY:-}" ] || [ "${UNSIGNED_PKG:-0}" = 1 ]; then
    # two components in one installer: "core" (extension, bridge, license texts; required) and "companion" (the menu
    # bar app; selected by default, can be deselected under Customize, or with installer -applyChoiceChangesXML)
    CORE="$STAGE/pkgroot/core" APPROOT="$STAGE/pkgroot/companion"
    mkdir -p "$CORE/Library/Audio/Plug-Ins/VST3" "$CORE/Library/Application Support/cubase-mcp/bin" "$STAGE/pkgs"
    ditto "$STAGE/zip/CubaseMCP.vst3" "$CORE/Library/Audio/Plug-Ins/VST3/CubaseMCP.vst3"
    ditto "$STAGE/zip/cubase-mcp-stdio" "$CORE/Library/Application Support/cubase-mcp/bin/cubase-mcp-stdio"
    ditto "$STAGE/zip/licenses" "$CORE/Library/Application Support/cubase-mcp/licenses"
    # connecting the assistants (the choice "connect" runs it) and the uninstaller, which takes those connections back
    install -m 755 "$ROOT/packaging/pkg-scripts/connect-clients" "$CORE/Library/Application Support/cubase-mcp/connect-clients"
    install -m 755 "$ROOT/packaging/pkg-scripts/uninstall" "$CORE/Library/Application Support/cubase-mcp/uninstall"
    HAVE_APP=0
    if [ -d "$STAGE/zip/Cubase MCP.app" ]; then
        HAVE_APP=1
        mkdir -p "$APPROOT/Applications"
        ditto "$STAGE/zip/Cubase MCP.app" "$APPROOT/Applications/Cubase MCP.app"
    fi
    # each component: its bundles go exactly where the package says (not "relocated" to a copy elsewhere, such as the
    # companion in ~/Applications or a build folder), an older version installs over a newer one (rollback), and its
    # own copy of the postinstall, told which part it handles (per-user copies from install.sh go to the Trash)
    component() { # name identifier root
        local name="$1" id="$2" root="$3" plist="$STAGE/$1.plist" scripts="$STAGE/scripts-$1" i n
        pkgbuild --analyze --root "$root" "$plist" >/dev/null
        n="$(plutil -convert json -o - "$plist" | python3 -c 'import json,sys; print(len(json.load(sys.stdin)))')"
        for ((i = 0; i < n; i++)); do
            plutil -replace "$i.BundleIsRelocatable" -bool NO "$plist"
            plutil -replace "$i.BundleIsVersionChecked" -bool NO "$plist"
            plutil -replace "$i.BundleOverwriteAction" -string upgrade "$plist"
        done
        mkdir -p "$scripts"
        cp "$ROOT/packaging/pkg-scripts/postinstall" "$scripts/postinstall"
        if [ "$name" = core ]; then
            cp "$ROOT/packaging/pkg-scripts/preinstall" "$ROOT/packaging/pkg-scripts/migrate-display-name.pl" "$ROOT/packaging/pkg-scripts/select-tracks.xml" "$scripts/"
        fi
        printf '%s\n' "$name" >"$scripts/component"
        pkgbuild --root "$root" --component-plist "$plist" --scripts "$scripts" --identifier "$id" \
            --version "$VERSION" --install-location / "$STAGE/pkgs/$name.pkg"
    }
    component core io.github.johannhartmann.cubase-mcp "$CORE"
    [ "$HAVE_APP" = 1 ] && component companion io.github.johannhartmann.cubase-mcp.companion "$APPROOT"
    # "connect": no files, only its postinstall (connect-clients for the user at the console); without a payload it
    # leaves no receipt
    mkdir -p "$STAGE/scripts-connect"
    cp "$ROOT/packaging/pkg-scripts/postinstall" "$ROOT/packaging/pkg-scripts/connect-clients" "$STAGE/scripts-connect/"
    printf 'connect\n' >"$STAGE/scripts-connect/component"
    pkgbuild --nopayload --scripts "$STAGE/scripts-connect" --identifier io.github.johannhartmann.cubase-mcp.connect \
        --version "$VERSION" "$STAGE/pkgs/connect.pkg"
    {
        cat <<XML
<?xml version="1.0" encoding="utf-8"?>
<installer-gui-script minSpecVersion="2">
    <title>MCP for Cubase $VERSION</title>
    <options customize="allow" require-scripts="false" hostArchitectures="arm64"/>
    <domains enable_localSystem="true"/>
    <welcome file="welcome.html"/>
    <conclusion file="finish.html"/>
    <choices-outline>
        <line choice="core"/>
XML
        [ "$HAVE_APP" = 1 ] && echo '        <line choice="companion"/>'
        echo '        <line choice="connect"/>'
        cat <<XML
    </choices-outline>
    <choice id="core" title="coreTitle" description="coreDescription" enabled="false" selected="true">
        <pkg-ref id="io.github.johannhartmann.cubase-mcp"/>
    </choice>
    <pkg-ref id="io.github.johannhartmann.cubase-mcp" version="$VERSION" onConclusion="none">core.pkg</pkg-ref>
XML
        if [ "$HAVE_APP" = 1 ]; then
            cat <<XML
    <choice id="companion" title="companionTitle" description="companionDescription" start_selected="true">
        <pkg-ref id="io.github.johannhartmann.cubase-mcp.companion"/>
    </choice>
    <pkg-ref id="io.github.johannhartmann.cubase-mcp.companion" version="$VERSION" onConclusion="none">companion.pkg</pkg-ref>
XML
        fi
        cat <<XML
    <choice id="connect" title="connectTitle" description="connectDescription" start_selected="false">
        <pkg-ref id="io.github.johannhartmann.cubase-mcp.connect"/>
    </choice>
    <pkg-ref id="io.github.johannhartmann.cubase-mcp.connect" version="$VERSION" onConclusion="none">connect.pkg</pkg-ref>
XML
        echo '</installer-gui-script>'
    } >"$STAGE/distribution.xml"
    sign=()
    [ -n "${INSTALLER_IDENTITY:-}" ] && sign=(--sign "$INSTALLER_IDENTITY" --timestamp)
    cp -R "$ROOT/packaging/installer-ui" "$STAGE/ui"
    # productbuild drops standalone PNG resources. Keep the image inside the HTML.
    python3 - "$ROOT/packaging/icons/icon.png" "$STAGE/ui" <<'PYTHON'
import base64
import sys
from pathlib import Path
src = "data:image/png;base64," + base64.b64encode(Path(sys.argv[1]).read_bytes()).decode("ascii")
for page in Path(sys.argv[2]).glob("*.lproj/*.html"):
    page.write_text(page.read_text().replace('src="icon.png"', f'src="{src}"'))
PYTHON
    productbuild --resources "$STAGE/ui" --distribution "$STAGE/distribution.xml" --package-path "$STAGE/pkgs" \
        ${sign[@]+"${sign[@]}"} "$DIST/CubaseMCP-macos-arm64.pkg" >/dev/null
    if [ "$NOTARIZED" = 1 ]; then
        notarize "$DIST/CubaseMCP-macos-arm64.pkg"
        xcrun stapler staple "$DIST/CubaseMCP-macos-arm64.pkg"
        xcrun stapler validate "$DIST/CubaseMCP-macos-arm64.pkg"
    fi
fi

# Keep the downloadable installer self-contained, including for --from.
python3 - "$ROOT/packaging" >"$DIST/install.sh" <<'PYTHON'
from pathlib import Path
import sys
src = Path(sys.argv[1])
script = (src / "install.sh").read_text()
helper = (src / "pkg-scripts/migrate-display-name.pl").read_text()
begin, end = "    # BEGIN EMBED MIGRATION", "    # END EMBED MIGRATION"
if script.count(begin) != 1 or script.count(end) != 1 or script.index(begin) >= script.index(end):
    raise SystemExit("missing migration markers")
print(script[:script.index(begin)] + """    /usr/bin/perl - "$HOME" <<'MIGRATION'
""" + helper.rstrip() + "\nMIGRATION" + script[script.index(end)+len(end):], end="")
PYTHON
chmod 755 "$DIST/install.sh"

MCPB_SHA="$(shasum -a 256 "$DIST/cubase-mcp.mcpb" | awk '{print $1}')"
sed -e "s/@VERSION@/$VERSION/g" -e "s/@MCPB_SHA256@/$MCPB_SHA/g" "$ROOT/packaging/server.json.in" >"$DIST/server.json"
python3 -c "import json,sys; json.load(open(sys.argv[1]))" "$DIST/server.json"

(cd "$DIST" && shasum -a 256 CubaseMCP-macos-arm64.zip cubase-mcp.mcpb cubase-mcp-plugin.zip install.sh $(ls CubaseMCP-macos-arm64.pkg 2>/dev/null) >SHA256SUMS)

echo
echo "dist/ (signed: $([ -n "${CODESIGN_IDENTITY:-}" ] && echo yes || echo no), notarized: $([ "$NOTARIZED" = 1 ] && echo yes || echo no))"
ls -l "$DIST"
cat "$DIST/SHA256SUMS"
