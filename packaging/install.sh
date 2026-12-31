#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Johann-Peter Hartmann
#
# Installs MCP for Cubase in your home folder:
#   - CubaseMCP.vst3     -> ~/Library/Audio/Plug-Ins/VST3/   (the extension Cubase loads)
#   - cubase-mcp-stdio   -> ~/Library/Application Support/cubase-mcp/bin/   (bridge for stdio clients)
#
#   curl -fsSL https://github.com/johannhartmann/cubase-mcp/releases/latest/download/install.sh | bash
#
# Options:
#   --version vX.Y.Z   install that release instead of the latest
#   --from FILE.zip    install from a downloaded CubaseMCP-macos-arm64.zip (checked against SHA256SUMS next to it,
#                      if present)
#   --uninstall        remove what this script installs
#   --rollback         go back to the version this script replaced last (again: forward); Cubase must be closed
#   --connect CLIENT   also add the server to that client for this user, with the client's own command:
#                      claude-code (claude mcp add --scope user --transport http), codex (codex mcp add --url),
#                      antigravity (agy mcp add --type http; Gemini for Mac reads the same file), gemini-cli (gemini mcp add --transport http --scope user).
#                      Several: --connect claude-code,codex or the option twice. An existing entry named cubase-mcp is
#                      left as it is. With --uninstall: remove those entries. With the .pkg installed for all users:
#                      only connect, install nothing
#   --skills           also link the Agent Skills into ~/.agents/skills (Codex, Antigravity, Gemini CLI and others) and,
#                      if there is a ~/.claude, into ~/.claude/skills. The links lead into the installed extension, so
#                      updates change the skills too. A skill of the same name that is not ours is left alone.
#                      --uninstall removes the links. Not together with the MCP for Cubase plugin, which has the same skills
# The version it replaces (extension, bridge and companion with its MCP bundle) is kept in
# ~/Library/Application Support/cubase-mcp/previous for --rollback. While Cubase runs, nothing is replaced: quit Cubase
# first. The optional menu bar companion goes to ~/Applications; the license texts to
# ~/Library/Application Support/cubase-mcp/licenses.
# No admin rights, nothing outside your home folder; Cubase settings and projects are not touched.
set -euo pipefail

REPO="johannhartmann/cubase-mcp"
ASSET="CubaseMCP-macos-arm64.zip"
VST3_DIR="$HOME/Library/Audio/Plug-Ins/VST3"
SUPPORT_DIR="$HOME/Library/Application Support/cubase-mcp"
BIN_DIR="$SUPPORT_DIR/bin"
PREV_DIR="$SUPPORT_DIR/previous"
LICENSE_DIR="$SUPPORT_DIR/licenses"
APP_DIR="$HOME/Applications"
APP_ID="io.github.johannhartmann.cubase-mcp.companion"
COMPANION_NEEDS_EXTENSION="0.9.0" # the oldest extension the companion works with (CompanionCore Installation)
SYSTEM_VST3="${CUBASE_MCP_SYSTEM_VST3:-/Library/Audio/Plug-Ins/VST3/CubaseMCP.vst3}" # the signed .pkg installs here
ROLLBACK=0
VERSION=""
FROM=""
UNINSTALL=0
CONNECT=""
SKILLS=0
CLIENTS="claude-code, codex, antigravity, gemini-cli"
PORT="${CUBASE_MCP_PORT:-7720}"
URL="http://127.0.0.1:$PORT/mcp"

say() { printf '%s\n' "$*"; }
die() { printf 'MCP for Cubase install: %s\n' "$*" >&2; exit 1; }

while [ $# -gt 0 ]; do
    case "$1" in
        --version) VERSION="${2:-}"; shift 2 ;;
        --from) FROM="${2:-}"; shift 2 ;;
        --uninstall) UNINSTALL=1; shift ;;
        --rollback) ROLLBACK=1; shift ;;
        --connect)
            for c in $(printf '%s' "${2:-}" | tr ',' ' '); do
                case "$c" in
                    claude-code|codex|antigravity|gemini-cli) CONNECT="$CONNECT $c" ;;
                    *) die "--connect: '$c' is not supported; supported: $CLIENTS. Other clients: add the server URL $URL in the client (see docs/clients.md, Other clients). Nothing was changed." ;;
                esac
            done
            [ -n "${2:-}" ] || die "--connect needs a client: $CLIENTS"
            shift 2 ;;
        --skills) SKILLS=1; shift ;;
        -h|--help)
            say "Installs MCP for Cubase in your home folder (no admin rights)."
            say "options: --version vX.Y.Z | --from CubaseMCP-macos-arm64.zip | --rollback | --uninstall | --connect claude-code,codex,antigravity,gemini-cli | --skills"
            exit 0 ;;
        *) die "unknown option $1 (see --help)" ;;
    esac
done

[ "$(uname -s)" = "Darwin" ] || die "MCP for Cubase runs on macOS only"
[ "$(uname -m)" = "arm64" ] || die "MCP for Cubase needs a Mac with Apple silicon (arm64)"

trash() { # move to the Trash instead of deleting, so nothing is lost by accident
    local target="$1" name dest
    name="$(basename "$target")"
    dest="$HOME/.Trash/$name"
    local n=1 stamp
    stamp="$(date +%Y%m%d-%H%M%S)"
    while [ -e "$dest" ] || [ -L "$dest" ]; do # a name not taken yet, also for two removals within one second
        dest="$HOME/.Trash/$name $stamp${n:+-$n}"
        n=$((n + 1))
    done
    mv "$target" "$dest"
}

quit_companion() { # only if it runs: telling an app that is not running to quit would start it
    osascript -e "if application id \"$APP_ID\" is running then tell application id \"$APP_ID\" to quit" >/dev/null 2>&1 || true
}

cubase_running() {
    case "${CUBASE_MCP_TEST_CUBASE_RUNNING:-}" in 1) return 0 ;; 0) return 1 ;; esac # for tests/installer_test.sh
    pgrep -qf "Cubase [0-9]+\.app/Contents/MacOS" 2>/dev/null
}

find_cli() { # a client's CLI: on PATH, or where its installers put it
    local c
    for c in "$(command -v "$1" 2>/dev/null)" "$HOME/.local/bin/$1" "$HOME/.claude/local/$1" "/opt/homebrew/bin/$1" "/usr/local/bin/$1" \
        "/Applications/ChatGPT.app/Contents/Resources/codex-cli/bin/$1" \
        "/Applications/Gemini.app/Contents/Helpers/$1"; do
        [ -n "$c" ] && [ -x "$c" ] && { printf '%s' "$c"; return 0; }
    done
    return 1
}

client_label() {
    case "$1" in claude-code) echo "Claude Code" ;; codex) echo "Codex" ;; antigravity) echo "Antigravity and Gemini for Mac" ;; gemini-cli) echo "Gemini CLI" ;; esac
}
client_cli() { case "$1" in claude-code) echo claude ;; codex) echo codex ;; antigravity) echo agy ;; gemini-cli) echo gemini ;; esac; }
add_command() { # what the user would type
    case "$1" in
        claude-code) echo "claude mcp add --scope user --transport http cubase-mcp $URL" ;;
        codex) echo "codex mcp add cubase-mcp --url $URL" ;;
        antigravity) echo "agy mcp add --type http cubase-mcp $URL" ;;
        gemini-cli) echo "gemini mcp add --transport http --scope user cubase-mcp $URL" ;;
    esac
}
has_entry() { # $1 client, $2 its CLI
    case "$1" in
        claude-code) "$2" mcp get cubase-mcp >/dev/null 2>&1 ;;
        codex) grep -Eq '^[[:space:]]*\[mcp_servers\.("cubase-mcp"|cubase-mcp)\]' "${CODEX_HOME:-$HOME/.codex}/config.toml" 2>/dev/null ;;
        antigravity) grep -Eq '"cubase-mcp"[[:space:]]*:' "$HOME/.gemini/config/mcp_config.json" 2>/dev/null ;;
        gemini-cli) grep -Eq '"cubase-mcp"[[:space:]]*:' "$HOME/.gemini/settings.json" 2>/dev/null ;;
    esac
}

connect_client() { # through the client's own command; no configuration file is edited here
    local label cli
    label="$(client_label "$1")"
    say ""
    cli="$(find_cli "$(client_cli "$1")")" || {
        say "$label ($(client_cli "$1")) was not found, so MCP for Cubase was not added to it. Once it is installed:"
        say "  $(add_command "$1")"
        return 1
    }
    if has_entry "$1" "$cli"; then
        say "$label already has a server named cubase-mcp; it is left as it is."
        return 0
    fi
    local ok=1
    case "$1" in
        claude-code) "$cli" mcp add --scope user --transport http cubase-mcp "$URL" >/dev/null 2>&1 || ok=0 ;;
        codex) "$cli" mcp add cubase-mcp --url "$URL" >/dev/null 2>&1 || ok=0 ;;
        antigravity) "$cli" mcp add --type http cubase-mcp "$URL" >/dev/null 2>&1 || ok=0 ;;
        gemini-cli) "$cli" mcp add --transport http --scope user cubase-mcp "$URL" >/dev/null 2>&1 || ok=0 ;;
    esac
    if [ "$ok" = 1 ]; then
        say "Added MCP for Cubase to $label for this user ($URL)."
    else
        say "$label did not accept the server; add it yourself: $(add_command "$1")"
        return 1
    fi
}

disconnect_client() {
    local label cli
    label="$(client_label "$1")"
    cli="$(find_cli "$(client_cli "$1")")" || { say "$label was not found; no entry to remove there."; return 0; }
    has_entry "$1" "$cli" || return 0
    case "$1" in
        claude-code) "$cli" mcp remove --scope user cubase-mcp >/dev/null 2>&1 ;;
        codex|antigravity) "$cli" mcp remove cubase-mcp >/dev/null 2>&1 ;;
        gemini-cli) "$cli" mcp remove --scope user cubase-mcp >/dev/null 2>&1 ;;
    esac && say "Removed cubase-mcp from $label." || say "$label kept its cubase-mcp entry; remove it there."
}

connect_all() {
    local c rc=0
    for c in $CONNECT; do connect_client "$c" || rc=1; done
    return $rc
}

# --skills: links into the installed extension's bundle. A link is ours when it leads into such a bundle.
our_link() { [ -L "$1" ] && case "$(readlink "$1")" in */CubaseMCP.vst3/Contents/Resources/skills/*) return 0 ;; esac; return 1; }
unlink_skills() { # $1 = stale: only those whose skill is gone
    local l n=0
    for l in "$HOME/.agents/skills"/* "$HOME/.claude/skills"/*; do
        our_link "$l" || continue
        if [ "${1:-}" = stale ] && [ -e "$l" ]; then continue; fi
        rm "$l" && n=$((n + 1))
    done
    [ "$n" = 0 ] || [ "${1:-}" = stale ] || say "Removed the links to $n skills."
}
have_skill_links() {
    local l
    for l in "$HOME/.agents/skills"/* "$HOME/.claude/skills"/*; do our_link "$l" && return 0; done
    return 1
}
link_skills() {
    local src="$VST3_DIR/CubaseMCP.vst3/Contents/Resources/skills" dir s t n
    [ -e "$SYSTEM_VST3" ] && src="$SYSTEM_VST3/Contents/Resources/skills"
    [ -d "$src" ] || { say "The installed version has no Agent Skills to link."; unlink_skills stale; return 1; }
    for dir in "$HOME/.agents/skills" "$HOME/.claude/skills"; do
        [ "$dir" = "$HOME/.agents/skills" ] || [ -d "$HOME/.claude" ] || continue
        mkdir -p "$dir"
        n=0
        for s in "$src"/*/; do
            s="${s%/}"; t="$dir/$(basename "$s")"
            if our_link "$t"; then rm "$t"
            elif [ -e "$t" ] || [ -L "$t" ]; then say "$t is not from this installer; it is left as it is."; continue; fi
            ln -s "$s" "$t" && n=$((n + 1))
        done
        say "Linked $n Agent Skills into $dir."
    done
    unlink_skills stale
}

if [ "$UNINSTALL" = 1 ]; then
    for c in $CONNECT; do disconnect_client "$c"; done
    unlink_skills
    [ -e "$VST3_DIR/CubaseMCP.vst3" ] && trash "$VST3_DIR/CubaseMCP.vst3" && say "Moved CubaseMCP.vst3 to the Trash."
    [ -e "$BIN_DIR/cubase-mcp-stdio" ] && trash "$BIN_DIR/cubase-mcp-stdio" && say "Moved cubase-mcp-stdio to the Trash."
    if [ -e "$APP_DIR/Cubase MCP.app" ]; then
        quit_companion
        trash "$APP_DIR/Cubase MCP.app" && say "Moved Cubase MCP.app to the Trash."
    fi
    for f in CubaseMCP.vst3 cubase-mcp-stdio "Cubase MCP.app"; do [ -e "$PREV_DIR/$f" ] && trash "$PREV_DIR/$f"; done
    [ -e "$LICENSE_DIR" ] && trash "$LICENSE_DIR"
    rmdir "$PREV_DIR" "$BIN_DIR" 2>/dev/null || true
    if [ -e "$SYSTEM_VST3" ]; then
        say "MCP for Cubase is also installed for all users (the .pkg); removing that copy needs an administrator:"
        say "  sudo rm -rf \"$SYSTEM_VST3\" \"/Library/Application Support/cubase-mcp\" \"/Applications/Cubase MCP.app\""
        say "  sudo pkgutil --forget io.github.johannhartmann.cubase-mcp"
    fi
    say "Your settings (access.json) and comparisons stay in $SUPPORT_DIR."
    [ -n "$CONNECT" ] || say "MCP for Cubase is uninstalled. Remove it from your MCP clients too (claude mcp remove cubase-mcp, codex mcp remove cubase-mcp, or this script with --uninstall --connect and the clients)."
    [ -z "$CONNECT" ] || say "MCP for Cubase is uninstalled."
    cubase_running && say "Cubase is running: it unloads the extension at its next start."
    exit 0
fi

version_of() { /usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' "$1/Contents/Info.plist" 2>/dev/null || echo '?'; }

# a move of the rollback swap, counted: tests make move N fail with CUBASE_MCP_TEST_FAIL_MOVE="N ..." (tests/installer_test.sh)
MOVES=0
counted_mv() {
    MOVES=$((MOVES + 1))
    case " ${CUBASE_MCP_TEST_FAIL_MOVE:-} " in *" $MOVES "*) return 1 ;; esac
    mv "$1" "$2" 2>/dev/null
}
newer() { [ "$1" != "$2" ] && [ "$(printf '%s\n%s\n' "$1" "$2" | sort -V | tail -1)" = "$1" ]; } # newer A B: A > B
state() { # what is where, for a message after a failed swap
    local p
    for p in "$VST3_DIR/CubaseMCP.vst3" "$BIN_DIR/cubase-mcp-stdio" "$APP_DIR/Cubase MCP.app" \
        "$PREV_DIR/CubaseMCP.vst3" "$PREV_DIR/cubase-mcp-stdio" "$PREV_DIR/Cubase MCP.app"; do
        if [ -d "$p" ]; then say "    $p: $(version_of "$p")"; elif [ -e "$p" ]; then say "    $p: present"; else say "    $p: missing"; fi
    done
    [ -d "${SWAP:-/nonexistent}" ] && for p in "$SWAP"/*; do [ -e "$p" ] && say "    $p: left in the swap folder"; done
    return 0
}

if [ "$ROLLBACK" = 1 ]; then
    cubase_running && die "Cubase is running: quit it first (the extension can only be replaced while Cubase is closed). Nothing was changed."
    [ -d "$PREV_DIR/CubaseMCP.vst3" ] || die "no previous version is kept in $PREV_DIR"
    FROM_V="$(version_of "$VST3_DIR/CubaseMCP.vst3")"; TO_V="$(version_of "$PREV_DIR/CubaseMCP.vst3")"
    # validate the kept set before anything moves
    [ "$TO_V" != "?" ] || die "the kept extension has no readable version. Nothing was changed."
    if [ -e "$PREV_DIR/cubase-mcp-stdio" ] && [ ! -x "$PREV_DIR/cubase-mcp-stdio" ]; then die "the kept bridge is not executable. Nothing was changed."; fi
    # an incomplete kept set would leave the extension without a bridge: the current one would move away, none in its place
    if [ -e "$BIN_DIR/cubase-mcp-stdio" ] && [ ! -e "$PREV_DIR/cubase-mcp-stdio" ]; then
        die "the kept version has no stdio bridge ($PREV_DIR/cubase-mcp-stdio): rolling back would leave none. Install that version again with install.sh --version instead. Nothing was changed."
    fi
    ITEMS=("$VST3_DIR/CubaseMCP.vst3|$PREV_DIR/CubaseMCP.vst3" "$BIN_DIR/cubase-mcp-stdio|$PREV_DIR/cubase-mcp-stdio")
    APP_NOTE=""
    if [ -d "$PREV_DIR/Cubase MCP.app" ]; then
        [ "$(version_of "$PREV_DIR/Cubase MCP.app")" != "?" ] || die "the kept companion has no readable version. Nothing was changed."
        if [ -e "$APP_DIR/Cubase MCP.app/Contents/Resources/cubase-mcp.mcpb" ] && [ ! -s "$PREV_DIR/Cubase MCP.app/Contents/Resources/cubase-mcp.mcpb" ]; then
            die "the kept companion has no MCP bundle (cubase-mcp.mcpb). Nothing was changed."
        fi
        ITEMS+=("$APP_DIR/Cubase MCP.app|$PREV_DIR/Cubase MCP.app")
        APP_NOTE=" The companion (with its MCP bundle) goes back with it."
    elif [ -d "$APP_DIR/Cubase MCP.app" ]; then
        # the companion stays: it works with extensions from $COMPANION_NEEDS_EXTENSION on
        newer "$COMPANION_NEEDS_EXTENSION" "$TO_V" &&
            die "the companion installed needs extension $COMPANION_NEEDS_EXTENSION or later, the kept one is $TO_V. Nothing was changed."
        APP_NOTE=" The companion stays at $(version_of "$APP_DIR/Cubase MCP.app") (it works with extension $COMPANION_NEEDS_EXTENSION and later)."
    fi
    SWAP="$PREV_DIR/.swap-$$"
    [ -e "$SWAP" ] && die "$SWAP is left from an earlier rollback: move its contents back first. Nothing was changed."
    mkdir -p "$SWAP" "$VST3_DIR" "$BIN_DIR" "$APP_DIR"
    [ "${#ITEMS[@]}" -gt 2 ] && quit_companion
    # the plan: each installed file to the swap folder, each kept one into place, the swapped ones to the kept place
    SRC=(); DST=()
    for item in "${ITEMS[@]}"; do cur="${item%%|*}"; [ -e "$cur" ] && { SRC+=("$cur"); DST+=("$SWAP/$(basename "$cur")"); }; done
    for item in "${ITEMS[@]}"; do cur="${item%%|*}"; prev="${item##*|}"; [ -e "$prev" ] && { SRC+=("$prev"); DST+=("$cur"); }; done
    for item in "${ITEMS[@]}"; do cur="${item%%|*}"; prev="${item##*|}"; [ -e "$cur" ] && { SRC+=("$SWAP/$(basename "$cur")"); DST+=("$prev"); }; done
    DONE=0
    for i in "${!SRC[@]}"; do
        if counted_mv "${SRC[$i]}" "${DST[$i]}"; then DONE=$((DONE + 1)); continue; fi
        WHY="moving ${SRC[$i]} to ${DST[$i]} failed"
        # undo every move made so far, newest first
        j=$((DONE - 1))
        while [ "$j" -ge 0 ]; do
            counted_mv "${DST[$j]}" "${SRC[$j]}" || break
            j=$((j - 1))
        done
        if [ "$j" -lt 0 ]; then
            rmdir "$SWAP" 2>/dev/null || true
            die "rollback failed: $WHY. Everything was put back: the installed version is unchanged ($FROM_V)."
        fi
        say "MCP for Cubase install: rollback failed: $WHY, and the files could not all be put back. Now:" >&2
        state >&2
        die "to recover, keep Cubase closed and install a complete version again: install.sh --from CubaseMCP-macos-arm64.zip (or move the files above back by hand)."
    done
    rmdir "$SWAP"
    say "Rolled back from $FROM_V to $TO_V.$APP_NOTE --rollback again goes forward to $FROM_V."
    have_skill_links && { link_skills || true; } # the other version's set
    exit 0
fi

cubase_running && die "Cubase is running: quit it first, then run the installer again (the extension is replaced only while Cubase is closed). Nothing was changed."
if [ -e "$SYSTEM_VST3" ] && [ -n "$CONNECT$([ "$SKILLS" = 0 ] || echo skills)" ]; then
    say "MCP for Cubase is installed for all users ($SYSTEM_VST3, from the .pkg installer); nothing to install."
    rc=0
    connect_all || rc=1
    [ "$SKILLS" = 0 ] || link_skills || rc=1
    exit $rc
fi
if [ -e "$SYSTEM_VST3" ]; then
    die "MCP for Cubase is installed for all users ($SYSTEM_VST3, from the .pkg installer). Update it with the .pkg, or remove that copy first (it needs an administrator); two copies would load the same extension twice. Nothing was changed."
fi

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

if [ -n "$FROM" ]; then
    [ -f "$FROM" ] || die "$FROM not found"
    cp "$FROM" "$WORK/$ASSET"
    SUMS="$(dirname "$FROM")/SHA256SUMS"
    [ -f "$SUMS" ] && cp "$SUMS" "$WORK/SHA256SUMS"
else
    if [ -n "$VERSION" ]; then
        case "$VERSION" in v*) ;; *) VERSION="v$VERSION" ;; esac
        BASE="https://github.com/$REPO/releases/download/$VERSION"
    else
        BASE="https://github.com/$REPO/releases/latest/download"
    fi
    say "Downloading MCP for Cubase ${VERSION:-(latest)} ..."
    curl -fsSL --proto '=https' -o "$WORK/$ASSET" "$BASE/$ASSET" || die "download failed: $BASE/$ASSET"
    curl -fsSL --proto '=https' -o "$WORK/SHA256SUMS" "$BASE/SHA256SUMS" || die "download failed: $BASE/SHA256SUMS"
fi

if [ -f "$WORK/SHA256SUMS" ]; then
    expected="$(awk -v f="$ASSET" '$2 == f || $2 == "*"f {print $1}' "$WORK/SHA256SUMS")"
    [ -n "$expected" ] || die "SHA256SUMS lists no $ASSET"
    actual="$(shasum -a 256 "$WORK/$ASSET" | awk '{print $1}')"
    [ "$expected" = "$actual" ] || die "checksum mismatch for $ASSET (expected $expected, got $actual)"
    say "Checksum verified."
elif [ -z "$FROM" ]; then
    die "no SHA256SUMS to verify the download"
fi

ditto -x -k "$WORK/$ASSET" "$WORK/x"
[ -d "$WORK/x/CubaseMCP.vst3" ] || die "$ASSET does not contain CubaseMCP.vst3"
[ -f "$WORK/x/cubase-mcp-stdio" ] || die "$ASSET does not contain cubase-mcp-stdio"
# A zip downloaded with a browser is quarantined; the copies installed here come from the verified archive.
xattr -dr com.apple.quarantine "$WORK/x" 2>/dev/null || true
codesign --verify --deep --strict "$WORK/x/CubaseMCP.vst3" 2>/dev/null || die "the code signature of CubaseMCP.vst3 is broken"
NEW_VERSION="$(/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' "$WORK/x/CubaseMCP.vst3/Contents/Info.plist" 2>/dev/null || echo '?')"

if [ ! -e "$SUPPORT_DIR" ] && [ ! -e "$VST3_DIR/CubaseMCP.vst3" ] && [ ! -e "$SYSTEM_VST3" ]; then
    (umask 077; mkdir -p "$SUPPORT_DIR"; set -C; echo '{"default":"assist"}' >"$SUPPORT_DIR/access.json")
fi
mkdir -p "$VST3_DIR" "$BIN_DIR"
KEPT_APP=0
if [ -e "$VST3_DIR/CubaseMCP.vst3" ]; then
    OLD_VERSION="$(version_of "$VST3_DIR/CubaseMCP.vst3")"
    # keep the replaced set (extension, bridge, companion with its MCP bundle) for --rollback; the set kept before
    # goes to the Trash
    mkdir -p "$PREV_DIR"
    for f in CubaseMCP.vst3 cubase-mcp-stdio "Cubase MCP.app"; do [ -e "$PREV_DIR/$f" ] && trash "$PREV_DIR/$f"; done
    mv "$VST3_DIR/CubaseMCP.vst3" "$PREV_DIR/CubaseMCP.vst3"
    [ -e "$BIN_DIR/cubase-mcp-stdio" ] && mv "$BIN_DIR/cubase-mcp-stdio" "$PREV_DIR/cubase-mcp-stdio"
    if [ -d "$WORK/x/Cubase MCP.app" ] && [ -e "$APP_DIR/Cubase MCP.app" ]; then
        quit_companion
        mv "$APP_DIR/Cubase MCP.app" "$PREV_DIR/Cubase MCP.app"
        KEPT_APP=1
    fi
    say "Replacing CubaseMCP.vst3 ${OLD_VERSION} (kept for --rollback$([ "$KEPT_APP" = 1 ] && echo ", with its companion"))."
fi
if [ -e "$VST3_DIR/FlowMCPBridge.vst3" ]; then
    say "Moving FlowMCPBridge.vst3 (versions before 0.6.0, same plug-in class) to the Trash."
    trash "$VST3_DIR/FlowMCPBridge.vst3"
fi
ditto "$WORK/x/CubaseMCP.vst3" "$VST3_DIR/CubaseMCP.vst3"
ditto "$WORK/x/cubase-mcp-stdio" "$BIN_DIR/cubase-mcp-stdio"
chmod 755 "$BIN_DIR/cubase-mcp-stdio"
if [ -d "$WORK/x/licenses" ]; then
    rm -rf "$LICENSE_DIR"
    ditto "$WORK/x/licenses" "$LICENSE_DIR"
fi
if [ -d "$WORK/x/Cubase MCP.app" ]; then
    mkdir -p "$APP_DIR"
    if [ -e "$APP_DIR/Cubase MCP.app" ]; then
        quit_companion
        trash "$APP_DIR/Cubase MCP.app"
    fi
    ditto "$WORK/x/Cubase MCP.app" "$APP_DIR/Cubase MCP.app"
    APP_NOTE="  Companion: $APP_DIR/Cubase MCP.app (optional setup and diagnostics utility)"
fi

# Older ZIPs do not include the preset. Preserve existing files and links.
presets="$HOME/Documents/Steinberg/Cubase/User Presets/Project Logical Editor"
preset="$presets/MCP for Cubase - Select tracks.xml"
if [ -f "$WORK/x/select-tracks.xml" ] && [ ! -e "$preset" ] && [ ! -L "$preset" ]; then
    mkdir -p "$presets" && (set -C; cat "$WORK/x/select-tracks.xml" >"$preset") ||
        say "Could not install the selection preset. See docs/install.md for manual setup."
fi

# package_release.sh embeds the helper for curl | bash.
migrate_display_name() {
    # BEGIN EMBED MIGRATION
    [ -f "$0" ] && /usr/bin/perl - "$HOME" <"$(dirname "$0")/pkg-scripts/migrate-display-name.pl"
    # END EMBED MIGRATION
}
migrate_display_name || echo "Could not migrate all display names. Quit Cubase and rerun the installer." >&2

BRIDGE="$BIN_DIR/cubase-mcp-stdio"
cat <<EOF

MCP for Cubase $NEW_VERSION is installed.
  Extension: $VST3_DIR/CubaseMCP.vst3
  Bridge:    $BRIDGE
${APP_NOTE:-}
  Licenses:  $LICENSE_DIR

Next steps
  1. $(cubase_running && echo "Restart Cubase (it is running now)." || echo "Start Cubase.")
     The first time: open the right zone and activate "MCP for Cubase" among the Project Plug-ins.
     Cubase loads it at every start from then on.
  2. Connect your MCP client to $URL

     Claude Code:
       claude mcp add --scope user --transport http cubase-mcp $URL
     Codex:
       codex mcp add cubase-mcp --url $URL
     (or run this installer with --connect claude-code,codex,antigravity,gemini-cli)

     The plugin for these assistants connects them and adds the Agent Skills in one step:
       https://github.com/johannhartmann/cubase-mcp-plugin
     (or only the skills: this installer with --skills)

     Claude Desktop: install cubase-mcp.mcpb from the release page (double-click), or add to
     ~/Library/Application Support/Claude/claude_desktop_config.json:
       "mcpServers": { "cubase-mcp": { "command": "$BRIDGE" } }

     Other clients: Streamable HTTP at the URL above, or the bridge as a stdio command.

Uninstall: curl -fsSL https://github.com/$REPO/releases/latest/download/install.sh | bash -s -- --uninstall
EOF

RC=0
if [ "$SKILLS" = 1 ] || have_skill_links; then say ""; link_skills || RC=1; fi
connect_all || RC=1
exit $RC
