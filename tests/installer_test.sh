#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Johann-Peter Hartmann
#
# install.sh in a throwaway home folder (issue #15): install, upgrade (the old version is kept), rollback and
# forward, deferral while Cubase runs, a second copy for all users, an interrupted download and a broken archive
# (nothing changes), uninstall; after each case the versions of extension, bridge, companion and MCP bundle.
# #37: a failure injected at every move of the rollback swap leaves exactly the state before, and the message says
# so; a failure of the undo too is reported with what is where. #45: the license texts are installed, and
# verify_release.sh rejects release files with a license text removed or emptied.
#
#   tests/installer_test.sh <dist-dir>      (after scripts/package_release.sh)
set -uo pipefail
DIST="${1:-dist}"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
FAIL=0
ok() { echo "ok   $*"; }
fail() { echo "FAIL $*"; FAIL=$((FAIL + 1)); }
check() { local name="$1"; shift; if "$@" >/dev/null 2>&1; then ok "$name"; else fail "$name"; fi; }

T="$(mktemp -d)"
trap 'rm -rf "$T"' EXIT
H="$T/home"
mkdir -p "$H/.Trash"
export CUBASE_MCP_TEST_CUBASE_RUNNING=0 CUBASE_MCP_SYSTEM_VST3="$T/system/CubaseMCP.vst3"
INSTALL() { HOME="$H" bash "$DIST/install.sh" "$@"; }
VST3="$H/Library/Audio/Plug-Ins/VST3/CubaseMCP.vst3"
BRIDGE="$H/Library/Application Support/cubase-mcp/bin/cubase-mcp-stdio"
APP="$H/Applications/Cubase MCP.app"
PREV="$H/Library/Application Support/cubase-mcp/previous"
ver() { /usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' "$1/Contents/Info.plist" 2>/dev/null; }
ditto -x -k "$DIST/CubaseMCP-macos-arm64.zip" "$T/rel"
VERSION="$(ver "$T/rel/CubaseMCP.vst3")"

mcpb_ver() { unzip -p "$1/Contents/Resources/cubase-mcp.mcpb" manifest.json 2>/dev/null | python3 -c 'import json,sys; print(json.load(sys.stdin)["version"])' 2>/dev/null; }
versions_are() { # extension bridge [companion, also the MCP bundle inside it]
    [ "$(ver "$VST3")" = "$1" ] && [ "$("$BRIDGE" --version)" = "$2" ] &&
        { [ -z "${3:-}" ] || [ ! -d "$T/rel/Cubase MCP.app" ] || { [ "$(ver "$APP")" = "$3" ] && [ "$(mcpb_ver "$APP")" = "$3" ]; }; }
}
# everything install.sh manages, with versions and contents: equal strings = an unchanged installation
snapshot() {
    local p
    for p in "$VST3" "$BRIDGE" "$APP" "$PREV/CubaseMCP.vst3" "$PREV/cubase-mcp-stdio" "$PREV/Cubase MCP.app"; do
        if [ -d "$p" ]; then printf '%s=%s/%s ' "$(basename "$p")" "$(ver "$p")" "$(mcpb_ver "$p")"
        elif [ -x "$p" ]; then printf '%s=%s ' "$(basename "$p")" "$("$p" --version 2>/dev/null)"
        else printf '%s=- ' "$(basename "$p")"; fi
    done
    ls -a "$PREV" 2>/dev/null | grep -c '^\.swap' | tr -d '\n'
}

# a fake newer release: the same files with version 9.9.9 (re-signed ad hoc; the bridge is a script that says 9.9.9)
mkdir -p "$T/new"
ditto "$T/rel" "$T/new"
/usr/libexec/PlistBuddy -c "Set :CFBundleShortVersionString 9.9.9" "$T/new/CubaseMCP.vst3/Contents/Info.plist"
codesign --force --sign - "$T/new/CubaseMCP.vst3" >/dev/null 2>&1
printf '#!/bin/sh\necho 9.9.9\n' >"$T/new/cubase-mcp-stdio"
chmod 755 "$T/new/cubase-mcp-stdio"
if [ -d "$T/new/Cubase MCP.app" ]; then
    /usr/libexec/PlistBuddy -c "Set :CFBundleShortVersionString 9.9.9" "$T/new/Cubase MCP.app/Contents/Info.plist"
    # the embedded MCP bundle says 9.9.9 too, so the test sees which companion carries which bundle
    mkdir -p "$T/mcpb9" && unzip -q "$T/new/Cubase MCP.app/Contents/Resources/cubase-mcp.mcpb" -d "$T/mcpb9"
    sed -i '' -e "s/\"version\": *\"$VERSION\"/\"version\": \"9.9.9\"/" "$T/mcpb9/manifest.json"
    rm "$T/new/Cubase MCP.app/Contents/Resources/cubase-mcp.mcpb"
    (cd "$T/mcpb9" && zip -q -X -r "$T/new/Cubase MCP.app/Contents/Resources/cubase-mcp.mcpb" .)
    codesign --force --sign - "$T/new/Cubase MCP.app" >/dev/null 2>&1
fi
(cd "$T/new" && ditto -c -k --norsrc --noextattr . "$T/newer.zip")

# Legacy display names can survive even when the previous bundle is gone.
name_fixture() {
    local prefs="$1/Library/Preferences/Cubase 16" uid=5B7E2A116C4D4F0A9E3B1C770F1A2B3C
    mkdir -p "$prefs"
    cat >"$T/defaults" <<XML
<root description="Änderungen">
<member name="ProjectPluginDevice"><member name="ProjectPlugin0">
<string name="ProjectPluginName" note='previous value="Flow MCP Bridge"' value="Flow MCP Bridge" wide="true"/>
<string name="ProjectPluginFuid" value="$uid"/>
<member name="Plugin"><member name="Plugin UID"><string name="GUID" value="$uid"/></member>
<string name="Plugin Name" value="Flow MCP Bridge" wide="true"/>
<string name="Original Plugin Name" value="Flow MCP Bridge"/></member>
</member></member></root>
XML
    tr '\n' '\r' <"$T/defaults" >"$prefs/Defaults.xml"
    sed '/wide="true"/s/value="Flow MCP Bridge" wide/value="MCP for Cubase" wide/' "$T/defaults" | tr '\n' '\r' >"$T/expected-defaults"
    cat >"$prefs/VstPlugInfoV4.xml" <<XML
<root>
<obj class="VstPlugInfo"><string name="uid" value="$uid"/><string name="name" value="Cubase MCP"/></obj>
<obj class="VstPlugInfo"><string name="uid" value="other"/><string name="name" value="Cubase MCP"/></obj>
<obj class="VstPlugInfo"><string name="uid" value="$uid"/><string name="name" value="Custom"/></obj>
<obj class="VstPlugInfo"><string name="uid" value="$uid"/><string name="uid" value="other"/><string name="name" value="Cubase MCP"/></obj>
</root>
XML
    sed '2s/Cubase MCP/MCP for Cubase/' "$prefs/VstPlugInfoV4.xml" >"$T/expected-cache"
    cp "$prefs/Defaults.xml" "$T/before-defaults"
    cp "$prefs/VstPlugInfoV4.xml" "$T/before-cache"
}
check_names() {
    local prefs="$1/Library/Preferences/Cubase 16"
    check "$2: both project labels, CR and unrelated fields" cmp "$T/expected-defaults" "$prefs/Defaults.xml"
    check "$2: only our unambiguous cache entry" cmp "$T/expected-cache" "$prefs/VstPlugInfoV4.xml"
    check "$2: one exact Defaults backup" cmp "$T/before-defaults" "$prefs"/Defaults.xml.before-cubase-mcp-*
    check "$2: one exact cache backup" cmp "$T/before-cache" "$prefs"/VstPlugInfoV4.xml.before-cubase-mcp-*
}
name_fixture "$H"
mkdir -p "$H/Library/Preferences/Cubase 17.5" "$H/Library/Preferences/Other 16"
cp "$T/before-cache" "$H/Library/Preferences/Cubase 17.5/VstPlugInfoV4.xml"
cp "$T/before-cache" "$H/Library/Preferences/Other 16/VstPlugInfoV4.xml"
check "install $VERSION" INSTALL --from "$DIST/CubaseMCP-macos-arm64.zip"
check_names "$H" install.sh
PRESET="$H/Documents/Steinberg/Cubase/User Presets/Project Logical Editor/MCP for Cubase - Select tracks.xml"
check "ZIP installs the selection preset" cmp "$ROOT/packaging/pkg-scripts/select-tracks.xml" "$PRESET"
echo 'personal preset' > "$PRESET"
check "future Cubase preference folder" cmp "$T/expected-cache" "$H/Library/Preferences/Cubase 17.5/VstPlugInfoV4.xml"
check "unrelated preference folder" cmp "$T/before-cache" "$H/Library/Preferences/Other 16/VstPlugInfoV4.xml"
POLICY="$H/Library/Application Support/cubase-mcp/access.json"
check "new ZIP installation selects assist" grep -q assist "$POLICY"
mv "$POLICY" "$T/first-policy"
check "versions after install: extension, bridge, companion $VERSION" versions_are "$VERSION" "$VERSION" "$VERSION"
check "the MCP bundle has the same version" bash -c "unzip -p '$DIST/cubase-mcp.mcpb' manifest.json | grep -q '\"version\": *\"$VERSION\"'"
LIC="$H/Library/Application Support/cubase-mcp/licenses"
check "the license texts are installed (LICENSE, NOTICE, JSON for Modern C++, VST 3 SDK)" bash -c "for f in LICENSE NOTICE COMPONENTS.txt nlohmann-json-LICENSE.MIT vst3sdk-LICENSE.txt; do test -s '$LIC/'\$f || exit 1; done"

check "upgrade to 9.9.9" INSTALL --from "$T/newer.zip"
check "upgrade preserves existing selection preset" grep -qx 'personal preset' "$PRESET"
check "upgrade preserves absent policy" test ! -e "$POLICY"
check "versions after upgrade: 9.9.9" versions_are 9.9.9 9.9.9 9.9.9
check "the replaced $VERSION is kept for rollback" test "$(ver "$PREV/CubaseMCP.vst3")" = "$VERSION"
if [ -d "$T/rel/Cubase MCP.app" ]; then
    check "... with its companion and that companion's MCP bundle" bash -c "test '$(ver "$PREV/Cubase MCP.app")' = '$VERSION' && test '$(mcpb_ver "$PREV/Cubase MCP.app")' = '$VERSION'"
fi
UPGRADED="$(snapshot)"

check "rollback" INSTALL --rollback
check "versions after rollback: $VERSION (extension, bridge, companion, MCP bundle)" versions_are "$VERSION" "$VERSION" "$VERSION"
check "... and 9.9.9 is kept to go forward" test "$(ver "$PREV/CubaseMCP.vst3")" = 9.9.9
check "rollback again goes forward" INSTALL --rollback
check "versions forward again: 9.9.9 (extension, bridge, companion, MCP bundle)" versions_are 9.9.9 9.9.9 9.9.9
check "forward again is exactly the upgraded installation" test "$(snapshot)" = "$UPGRADED"

# a failure at each move of the swap: everything is put back and the message says so (#37)
# count the moves of a complete swap (it rolls back; the next call goes forward again)
MOVES="$( (export CUBASE_MCP_TEST_FAIL_MOVE=999; HOME="$H" bash -x "$DIST/install.sh" --rollback 2>&1) | grep -c '^+* *counted_mv ')"
INSTALL --rollback >/dev/null 2>&1 # back to the upgraded state
check "the swap has moves to test ($MOVES)" test "$MOVES" -ge 6 -a "$(snapshot)" = "$UPGRADED"
for k in $(seq 1 "$MOVES"); do
    CUBASE_MCP_TEST_FAIL_MOVE="$k" INSTALL --rollback >"$T/out" 2>&1
    rc=$?
    check "a failure at move $k of $MOVES: refused, everything put back, the message says unchanged" \
        bash -c "test $rc -ne 0 && grep -q 'installed version is unchanged' '$T/out' && test '$(snapshot)' = '$UPGRADED'"
done
# the undo fails too: the message lists what is where and how to recover; checked in a copy of the home folder
ditto "$H" "$T/home2"
HOME="$T/home2" CUBASE_MCP_TEST_FAIL_MOVE="3 4" bash "$DIST/install.sh" --rollback >"$T/out" 2>&1
check "a failed undo is reported with what is where and how to recover" \
    bash -c "grep -q 'could not all be put back' '$T/out' && grep -q 'left in the swap folder' '$T/out' && grep -q 'install.sh --from' '$T/out'"
rm -rf "$T/home2"
# an incomplete kept set is refused before anything moves (#37): no bridge kept, or a kept companion without its bundle
ditto "$H" "$T/home3"
rm -f "$T/home3/Library/Application Support/cubase-mcp/previous/cubase-mcp-stdio"
HOME="$T/home3" bash "$DIST/install.sh" --rollback >"$T/out" 2>&1
check "a kept version without a bridge is refused, nothing moves" \
    bash -c "grep -q 'no stdio bridge' '$T/out' && test \"\$(/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' '$T/home3/Library/Audio/Plug-Ins/VST3/CubaseMCP.vst3/Contents/Info.plist')\" = 9.9.9"
rm -rf "$T/home3"
if [ -d "$PREV/Cubase MCP.app" ]; then
    ditto "$H" "$T/home3"
    rm -f "$T/home3/Library/Application Support/cubase-mcp/previous/Cubase MCP.app/Contents/Resources/cubase-mcp.mcpb"
    HOME="$T/home3" bash "$DIST/install.sh" --rollback >"$T/out" 2>&1
    check "a kept companion without its MCP bundle is refused" grep -q "no MCP bundle" "$T/out"
    rm -rf "$T/home3"
    # no companion kept: the installed one stays (it works with every extension from COMPANION_NEEDS_EXTENSION on)
    ditto "$H" "$T/home3"
    rm -rf "$T/home3/Library/Application Support/cubase-mcp/previous/Cubase MCP.app"
    HOME="$T/home3" bash "$DIST/install.sh" --rollback >"$T/out" 2>&1
    check "without a kept companion the installed one stays and the extension goes back" \
        bash -c "grep -q 'companion stays at 9.9.9' '$T/out' && test \"\$(/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' '$T/home3/Library/Audio/Plug-Ins/VST3/CubaseMCP.vst3/Contents/Info.plist')\" = '$VERSION'"
    rm -rf "$T/home3"
fi

CUBASE_MCP_TEST_CUBASE_RUNNING=1 INSTALL --from "$DIST/CubaseMCP-macos-arm64.zip" >"$T/out" 2>&1
check "while Cubase runs the installer refuses" grep -q "quit it first" "$T/out"
check "... and changes nothing" versions_are 9.9.9 9.9.9
CUBASE_MCP_TEST_CUBASE_RUNNING=1 INSTALL --rollback >"$T/out" 2>&1
check "rollback while Cubase runs refuses and changes nothing" bash -c "grep -q 'quit it first' '$T/out' && test \"\$(/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' '$VST3/Contents/Info.plist')\" = 9.9.9"

mkdir -p "$T/system/CubaseMCP.vst3"
INSTALL --from "$DIST/CubaseMCP-macos-arm64.zip" >"$T/out" 2>&1
check "a copy for all users (the .pkg) blocks a second per-user copy" grep -q "installed for all users" "$T/out"
check "... and changes nothing" versions_are 9.9.9 9.9.9
rm -rf "$T/system"

mkdir -p "$T/partial"
head -c 1000 "$DIST/CubaseMCP-macos-arm64.zip" >"$T/partial/CubaseMCP-macos-arm64.zip"
cp "$DIST/SHA256SUMS" "$T/partial/"
INSTALL --from "$T/partial/CubaseMCP-macos-arm64.zip" >"$T/out" 2>&1
check "an interrupted download fails the checksum" grep -q "checksum mismatch" "$T/out"
check "... and changes nothing" versions_are 9.9.9 9.9.9

mkdir -p "$T/broken" && echo x >"$T/broken/readme.txt" && (cd "$T/broken" && ditto -c -k . "$T/broken.zip")
INSTALL --from "$T/broken.zip" >"$T/out" 2>&1
check "a broken archive is refused" grep -q "does not contain" "$T/out"
check "... and changes nothing" versions_are 9.9.9 9.9.9

# the .pkg after a per-user installation (#3): its postinstall moves the per-user copies to the Trash (no extension
# loaded twice), links the per-user bridge to the installed one (client configurations keep working) and keeps the
# settings. The script from the .pkg when there is one (signed, or UNSIGNED_PKG=1), otherwise the source.
# The package's two components each run their own copy, told which part they handle (core: extension and bridge;
# companion: the optional menu bar app).
PRE="$ROOT/packaging/pkg-scripts/preinstall"
preflight() { CUBASE_MCP_PKG_HOME="$T/pkg-home" CUBASE_MCP_PKG_ROOT="$T/pkg-root" bash "$PRE"; }
POLICY="$T/pkg-home/Library/Application Support/cubase-mcp/access.json"
preflight
check "new pkg installation selects assist" grep -q assist "$POLICY"
echo '{"default":"paused","clients":{"test":"full"},"keys":{"test":"fixture-only-123456"},"allow":["save"]}' >"$POLICY"
cp "$POLICY" "$T/expected-policy"
preflight
check "pkg preserves existing policy and client keys" cmp "$T/expected-policy" "$POLICY"
mv "$POLICY" "$T/saved-policy"
preflight
check "pkg preserves absent policy" test ! -e "$POLICY"
mv "$T/pkg-home" "$T/prior-home"
mkdir -p "$T/pkg-root/Library/Audio/Plug-Ins/VST3/CubaseMCP.vst3"
preflight
check "system upgrade without settings folder preserves full" test ! -e "$POLICY"
POST="$ROOT/packaging/pkg-scripts/postinstall" POSTAPP="$POST"
PKGCORE() { CUBASE_MCP_PKG_COMPONENT=core bash "$POST" "$@"; }
PKGAPP() { CUBASE_MCP_PKG_COMPONENT=companion bash "$POSTAPP" "$@"; }
if [ -f "$DIST/CubaseMCP-macos-arm64.pkg" ]; then
    pkgutil --expand "$DIST/CubaseMCP-macos-arm64.pkg" "$T/pkgx" >/dev/null 2>&1
    POST="$T/pkgx/core.pkg/Scripts/postinstall"
    POSTAPP="$T/pkgx/companion.pkg/Scripts/postinstall"
    PKGCORE() { bash "$POST" "$@"; } # the component file next to each copy says which part it is
    PKGAPP() { bash "$POSTAPP" "$@"; }
fi
H3="$T/home3"
mkdir -p "$H3/.Trash"
HOME="$H3" bash "$DIST/install.sh" --from "$DIST/CubaseMCP-macos-arm64.zip" >/dev/null 2>&1
mkdir -p "$H3/Library/Audio/Plug-Ins/VST3/FlowMCPBridge.vst3"
echo '{}' >"$H3/Library/Application Support/cubase-mcp/access.json"
HOME="$H3" bash "$DIST/install.sh" --from "$DIST/CubaseMCP-macos-arm64.zip" --skills >/dev/null 2>&1
SYS="$T/sysroot"
mkdir -p "$SYS/Library/Application Support/cubase-mcp/bin" "$SYS/Library/Audio/Plug-Ins/VST3"
ditto "$T/rel/CubaseMCP.vst3" "$SYS/Library/Audio/Plug-Ins/VST3/CubaseMCP.vst3"
cp "$T/rel/cubase-mcp-stdio" "$SYS/Library/Application Support/cubase-mcp/bin/"
name_fixture "$H3"
CUBASE_MCP_PKG_HOME="$H3" CUBASE_MCP_PKG_ROOT="$SYS" PKGCORE >"$T/out" 2>&1
check_names "$H3" pkg
check "pkg postinstall (core) succeeds" test $? -eq 0
if [ -d "$T/rel/Cubase MCP.app" ]; then
    check "... the core part leaves the per-user companion alone (the companion can be deselected)" test -d "$H3/Applications/Cubase MCP.app"
    CUBASE_MCP_PKG_HOME="$H3" CUBASE_MCP_PKG_ROOT="$SYS" PKGAPP >"$T/out" 2>&1
    check "pkg postinstall (companion) succeeds and touches neither extension nor bridge" bash -c "test $? -eq 0 && ! grep -q 'VST3\|bridge\|stdio' '$T/out'"
fi
check "... the per-user extension (and the old FlowMCPBridge) are in the Trash" bash -c "test ! -e '$H3/Library/Audio/Plug-Ins/VST3/CubaseMCP.vst3' && test ! -e '$H3/Library/Audio/Plug-Ins/VST3/FlowMCPBridge.vst3' && test -d '$H3/.Trash/CubaseMCP.vst3' && test -d '$H3/.Trash/FlowMCPBridge.vst3'"
if [ -d "$T/rel/Cubase MCP.app" ]; then
    check "... the per-user companion is in the Trash" bash -c "test ! -e '$H3/Applications/Cubase MCP.app' && test -d '$H3/.Trash/Cubase MCP.app'"
fi
check "... the per-user bridge path links to the installed bridge and runs" bash -c "test -L '$H3/Library/Application Support/cubase-mcp/bin/cubase-mcp-stdio' && test \"\$('$H3/Library/Application Support/cubase-mcp/bin/cubase-mcp-stdio' --version)\" = '$VERSION'"
check "... links to the skills lead to the installed extension" bash -c "readlink '$H3/.agents/skills/cubase-listening' | grep -q '^$SYS/' && test -s '$H3/.agents/skills/cubase-listening/SKILL.md'"
check "... settings are kept" test -f "$H3/Library/Application Support/cubase-mcp/access.json"
{ CUBASE_MCP_PKG_HOME="$H3" CUBASE_MCP_PKG_ROOT="$SYS" PKGCORE; CUBASE_MCP_PKG_HOME="$H3" CUBASE_MCP_PKG_ROOT="$SYS" PKGAPP; } >"$T/out" 2>&1
check "pkg postinstall a second time (reinstall) changes nothing and succeeds" bash -c "test -L '$H3/Library/Application Support/cubase-mcp/bin/cubase-mcp-stdio' && ! grep -q 'moved' '$T/out'"
check_names "$H3" reinstall
name_fixture "$T/running"
CUBASE_MCP_TEST_CUBASE_RUNNING=1 CUBASE_MCP_PKG_HOME="$T/running" CUBASE_MCP_PKG_ROOT="$SYS" PKGCORE >"$T/out" 2>&1
check "running Cubase: defaults unchanged" cmp "$T/before-defaults" "$T/running/Library/Preferences/Cubase 16/Defaults.xml"
check "running Cubase: cache unchanged" cmp "$T/before-cache" "$T/running/Library/Preferences/Cubase 16/VstPlugInfoV4.xml"
check "running Cubase: log explains how to retry" grep -q 'close Cubase and rerun' "$T/out"
bad="$T/Bad Home/Library/Preferences/Cubase 16"
mkdir -p "$bad"
ln -s "$T/before-cache" "$bad/VstPlugInfoV4.xml"
cat "$T/before-defaults" "$T/before-defaults" >"$bad/Defaults.xml"
cp "$bad/Defaults.xml" "$T/malformed"
CUBASE_MCP_PKG_HOME="$T/Bad Home" CUBASE_MCP_PKG_ROOT="$SYS" PKGCORE >"$T/out" 2>&1
check "invalid XML left intact" cmp "$T/malformed" "$bad/Defaults.xml"
check "symlink left intact" test -L "$bad/VstPlugInfoV4.xml"
check "migration warning in installer log" grep -q 'could not migrate' "$T/out"


# --connect claude-code: through Claude Code's own command (a fake claude that records its calls), never twice
FAKE="$T/fakebin"; mkdir -p "$FAKE"
cat >"$FAKE/claude" <<'FAKEEOF'
#!/bin/sh
echo "$*" >>"$CLAUDE_LOG"
case "$1 $2" in
    "mcp get") [ -f "$CLAUDE_STATE" ] ;;
    "mcp add") : >"$CLAUDE_STATE" ;;
    "mcp remove") rm -f "$CLAUDE_STATE" ;;
    *) exit 2 ;;
esac
FAKEEOF
chmod 755 "$FAKE/claude"
cat >"$FAKE/codex" <<'FAKEEOF'
#!/bin/sh
echo "codex $*" >>"$CLAUDE_LOG"
cfg="$HOME/.codex/config.toml"
case "$1 $2" in
    "mcp add") mkdir -p "$HOME/.codex" && printf '[mcp_servers.%s]\nurl = "%s"\n' "$3" "$5" >>"$cfg" ;;
    "mcp remove") sed -i '' "/^\[mcp_servers\.$3\]/,+1d" "$cfg" ;;
    *) exit 2 ;;
esac
FAKEEOF
chmod 755 "$FAKE/codex"
CODEXCFG="$H/.codex/config.toml"
export CLAUDE_LOG="$T/claude.log" CLAUDE_STATE="$T/claude.state"
CINSTALL() { HOME="$H" PATH="$FAKE:$PATH" bash "$DIST/install.sh" "$@"; }
BEFORE="$(snapshot)"
CINSTALL --connect cursor >"$T/out" 2>&1
check "--connect with an unsupported client is refused before anything changes" bash -c "test $? -ne 0 && grep -q 'supported: claude-code' '$T/out' && test '$(snapshot)' = '$BEFORE' && test ! -e '$CLAUDE_LOG'"
CINSTALL --from "$DIST/CubaseMCP-macos-arm64.zip" --connect claude-code >"$T/out" 2>&1
check "--connect claude-code installs and adds the server with claude mcp add (user scope, HTTP)" bash -c "test $? -eq 0 && grep -qx 'mcp add --scope user --transport http cubase-mcp http://127.0.0.1:7720/mcp' '$CLAUDE_LOG' && grep -q 'Added MCP for Cubase to Claude Code' '$T/out'"
CINSTALL --from "$DIST/CubaseMCP-macos-arm64.zip" --connect claude-code >"$T/out" 2>&1
check "--connect claude-code again leaves the existing entry alone" bash -c "test $? -eq 0 && test \$(grep -c '^mcp add' '$CLAUDE_LOG') -eq 1 && grep -q 'left as it is' '$T/out'"
HOME="$H" PATH="/usr/bin:/bin" bash "$DIST/install.sh" --from "$DIST/CubaseMCP-macos-arm64.zip" --connect claude-code >"$T/out" 2>&1
check "--connect claude-code without Claude Code: installed, the command to run is shown, exit code not 0" bash -c "test $? -ne 0 && grep -q 'was not found' '$T/out' && grep -q 'claude mcp add --scope user --transport http cubase-mcp' '$T/out' && test -d '$VST3'"
mkdir -p "$(dirname "$CUBASE_MCP_SYSTEM_VST3")" && cp -R "$VST3" "$CUBASE_MCP_SYSTEM_VST3" && rm -f "$CLAUDE_STATE"
BEFORE="$(snapshot)"
CINSTALL --connect claude-code >"$T/out" 2>&1
check "--connect claude-code with the .pkg installed: connects, installs nothing" bash -c "test $? -eq 0 && grep -q 'nothing to install' '$T/out' && test -f '$CLAUDE_STATE' && test '$(snapshot)' = '$BEFORE'"
CINSTALL --connect codex,claude-code >"$T/out" 2>&1
check "--connect codex,claude-code: codex mcp add --url; Claude Code keeps its entry" bash -c "test $? -eq 0 && grep -qx 'codex mcp add cubase-mcp --url http://127.0.0.1:7720/mcp' '$CLAUDE_LOG' && grep -q '^\[mcp_servers.cubase-mcp\]' '$CODEXCFG' && grep -q 'Claude Code already has' '$T/out'"
CINSTALL --connect codex >"$T/out" 2>&1
check "--connect codex again leaves the entry in config.toml alone" bash -c "test $? -eq 0 && test \$(grep -c '^codex mcp add' '$CLAUDE_LOG') -eq 1 && grep -q 'Codex already has' '$T/out'"
rm -rf "$CUBASE_MCP_SYSTEM_VST3"
CINSTALL --uninstall --connect claude-code --connect codex >"$T/out" 2>&1
check "--uninstall --connect claude-code removes the entry too" bash -c "test $? -eq 0 && grep -qx 'mcp remove --scope user cubase-mcp' '$CLAUDE_LOG' && test ! -e '$CLAUDE_STATE' && grep -qx 'codex mcp remove cubase-mcp' '$CLAUDE_LOG' && ! grep -q cubase-mcp '$CODEXCFG'"
CINSTALL --from "$DIST/CubaseMCP-macos-arm64.zip" >/dev/null 2>&1 # installed again for the uninstall check below

# --connect antigravity,gemini-cli: the same, through their commands
for c in agy gemini; do
    cat >"$FAKE/$c" <<'FAKEEOF'
#!/bin/sh
n="$(basename "$0")"
echo "$n $*" >>"$CLAUDE_LOG"
cfg="$HOME/.gemini/settings.json"; [ "$n" = agy ] && cfg="$HOME/.gemini/config/mcp_config.json"
case "$1 $2" in
    "mcp add") mkdir -p "$(dirname "$cfg")" && echo '{"mcpServers": {"cubase-mcp": {}}}' >"$cfg" ;;
    "mcp remove") echo '{}' >"$cfg" ;;
    *) exit 2 ;;
esac
FAKEEOF
    chmod 755 "$FAKE/$c"
done
CINSTALL --from "$DIST/CubaseMCP-macos-arm64.zip" --connect antigravity,gemini-cli >"$T/out" 2>&1
check "--connect antigravity,gemini-cli uses agy mcp add and gemini mcp add" bash -c "test $? -eq 0 && grep -qx 'agy mcp add --type http cubase-mcp http://127.0.0.1:7720/mcp' '$CLAUDE_LOG' && grep -qx 'gemini mcp add --transport http --scope user cubase-mcp http://127.0.0.1:7720/mcp' '$CLAUDE_LOG'"
CINSTALL --from "$DIST/CubaseMCP-macos-arm64.zip" --connect antigravity,gemini-cli >"$T/out" 2>&1
check "... again leaves both entries alone" bash -c "test $? -eq 0 && test \$(grep -c '^[a-z]* mcp add.*http cubase-mcp\|^gemini mcp add' '$CLAUDE_LOG') -eq 2 && test \$(grep -c 'left as it is' '$T/out') -eq 2"

# --skills: links into the installed extension, never over a skill that is not ours
SK="$H/.agents/skills"
N="$(ls "$T/rel/CubaseMCP.vst3/Contents/Resources/skills" | wc -l | tr -d ' ')"
links() { local l n=0; for l in "$1"/*; do [ -L "$l" ] && [ -s "$l/SKILL.md" ] && n=$((n + 1)); done; echo "$n"; }
rm -rf "$H/.claude"
check "no skill was linked without --skills" test ! -e "$SK"
mkdir -p "$SK/cubase-topline" "$SK/other" && echo mine >"$SK/cubase-topline/SKILL.md"
INSTALL --from "$DIST/CubaseMCP-macos-arm64.zip" --skills >"$T/out" 2>&1
check "--skills links the skills, except one that is the user's own" bash -c "test $? -eq 0 && test $(links "$SK") -eq $((N - 1)) && grep -qx mine '$SK/cubase-topline/SKILL.md' && grep -q 'left as it is' '$T/out'"
check "... and no ~/.claude is made" test ! -e "$H/.claude"
mkdir -p "$H/.claude"
INSTALL --from "$DIST/CubaseMCP-macos-arm64.zip" --skills >"$T/out" 2>&1
check "--skills with a ~/.claude: there too" test "$(links "$H/.claude/skills")" = "$N"
ln -s "$VST3/Contents/Resources/skills/gone" "$SK/gone"; rm "$SK/cubase-listening"
INSTALL --from "$DIST/CubaseMCP-macos-arm64.zip" >"$T/out" 2>&1
check "an update without --skills keeps the links complete and removes stale ones" bash -c "test ! -L '$SK/gone' && test -L '$SK/cubase-listening'"
mkdir -p "$(dirname "$CUBASE_MCP_SYSTEM_VST3")" && cp -R "$VST3" "$CUBASE_MCP_SYSTEM_VST3"
INSTALL --skills >"$T/out" 2>&1
check "--skills with the .pkg installed: links lead to that copy, nothing is installed" bash -c "grep -q 'nothing to install' '$T/out' && readlink '$SK/cubase-listening' | grep -q '^$T/system/'"
rm -rf "$CUBASE_MCP_SYSTEM_VST3"

check "uninstall" INSTALL --uninstall
check "... removes the links and leaves the user's own skills" bash -c "test ! -L '$SK/cubase-listening' && test ! -L '$H/.claude/skills/cubase-topline' && grep -qx mine '$SK/cubase-topline/SKILL.md' && test -d '$SK/other'"
check "nothing left in place (extension, bridge, companion, kept version, licenses)" bash -c "test ! -e '$VST3' && test ! -e '$BRIDGE' && test ! -e '$APP' && test ! -e '$PREV/CubaseMCP.vst3' && test ! -e '$PREV/Cubase MCP.app' && test ! -e '$LIC'"

# verify_release.sh rejects release files with a license text removed or emptied (#45)
negative() { # negative NAME "what to do in the unpacked zip" [mcpb]
    local d="$T/neg-$1"
    mkdir -p "$d/x" && cp "$DIST"/* "$d/" 2>/dev/null
    if [ "${3:-}" = mcpb ]; then
        unzip -q "$d/cubase-mcp.mcpb" -d "$d/x" && (cd "$d/x" && eval "$2") && rm "$d/cubase-mcp.mcpb" && (cd "$d/x" && zip -q -X -r "$d/cubase-mcp.mcpb" .)
    else
        ditto -x -k "$d/CubaseMCP-macos-arm64.zip" "$d/x" && (cd "$d/x" && eval "$2") && rm "$d/CubaseMCP-macos-arm64.zip" &&
            (cd "$d/x" && ditto -c -k --norsrc --noextattr --noqtn . "$d/CubaseMCP-macos-arm64.zip")
    fi
    (cd "$d" && shasum -a 256 CubaseMCP-macos-arm64.zip cubase-mcp.mcpb cubase-mcp-plugin.zip install.sh >SHA256SUMS)
    bash "$ROOT/scripts/verify_release.sh" "$d" >"$T/out" 2>&1
}
check "verify_release.sh passes the release files as built" bash "$ROOT/scripts/verify_release.sh" "$DIST"
negative json "rm licenses/nlohmann-json-LICENSE.MIT"
check "verify_release.sh fails when the zip lacks the JSON for Modern C++ license" bash -c "test $? -ne 0 && grep -q 'license texts missing or empty: nlohmann-json-LICENSE.MIT' '$T/out'"
negative vst3 ": >CubaseMCP.vst3/Contents/Resources/licenses/vst3sdk-LICENSE.txt && codesign --force --sign - CubaseMCP.vst3 >/dev/null 2>&1"
check "verify_release.sh fails when the extension's VST 3 SDK license is empty" bash -c "test $? -ne 0 && grep -q 'extension bundle: license texts missing or empty: vst3sdk-LICENSE.txt' '$T/out'"
negative mcpb "rm NOTICE" mcpb
check "verify_release.sh fails when the MCP bundle lacks NOTICE" bash -c "test $? -ne 0 && grep -q 'mcpb: license texts missing or empty: NOTICE' '$T/out'"

echo "$FAIL failure(s)"
exit $((FAIL > 0))
