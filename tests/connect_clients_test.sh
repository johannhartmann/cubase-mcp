#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Johann-Peter Hartmann
#
# packaging/pkg-scripts/connect-clients (the installer's choice "Connect installed assistants") in a throwaway home
# folder, with stand-ins for the assistants' commands (codex, agy, gemini, claude) and Claude Desktop's configuration
# file: it connects what is installed, keeps everything else in Claude Desktop's file, adds nothing twice, leaves an
# existing entry or the plugin alone, links the skills only where no plugin brings them, survives a hanging command
# and a broken file, and "disconnect" takes back exactly what it added. Also the .pkg postinstall for the component
# "connect". macOS only (osascript).
#
#   tests/connect_clients_test.sh
set -uo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SCRIPT="$ROOT/packaging/pkg-scripts/connect-clients"
FAIL=0
ok() { echo "ok   $*"; }
fail() { echo "FAIL $*"; FAIL=$((FAIL + 1)); }
check() { local name="$1"; shift; if "$@" >/dev/null 2>&1; then ok "$name"; else fail "$name"; fi; }
[ "$(uname)" = Darwin ] || { echo "skipped: macOS only"; exit 0; }

T="$(mktemp -d)"
trap 'rm -rf "$T"' EXIT
BIN="$T/bin" SYS="$T/sys"
SKILLS="$SYS/Library/Audio/Plug-Ins/VST3/CubaseMCP.vst3/Contents/Resources/skills"
BRIDGE="$SYS/Library/Application Support/cubase-mcp/bin/cubase-mcp-stdio"
mkdir -p "$BIN" "$SKILLS/cubase-mixing" "$SKILLS/cubase-songwriting" "$(dirname "$BRIDGE")"
printf '#!/bin/sh\n' >"$BRIDGE"; chmod 755 "$BRIDGE"

# stand-ins: each logs its call and keeps its entry the way the real one does (a line or a JSON key in its file)
fake() { # name file kind(toml|json)
    cat >"$BIN/$1" <<EOF
#!/bin/bash
echo "$1 \$*" >>"$T/calls"
[ -n "\${HANG:-}" ] && [ "\$HANG" = "$1" ] && sleep 30
f="\$HOME/$2"; mkdir -p "\$(dirname "\$f")"
case "\$1 \$2" in
  "mcp add")
    if [ "$3" = toml ]; then printf '[mcp_servers.cubase-mcp]\nurl = "x"\n' >>"\$f"
    else echo '{"mcpServers": {"cubase-mcp": {"url": "x"}}}' >"\$f"; fi ;;
  "mcp remove")
    if [ "$3" = toml ]; then sed -i '' '/mcp_servers.cubase-mcp/,+1d' "\$f"
    else echo '{"mcpServers": {}}' >"\$f"; fi ;;
esac
EOF
    chmod 755 "$BIN/$1"
}
fake codex .codex/config.toml toml
fake agy .gemini/config/mcp_config.json json
fake gemini .gemini/settings.json json
fake claude .claude.json json

newhome() { H="$T/home$1"; mkdir -p "$H/Apps/Claude.app" "$H/.claude" "$H/Library/Application Support/Claude"; : >"$T/calls"; }
CONF() { echo "$H/Library/Application Support/Claude/claude_desktop_config.json"; }
RUN() {
    HOME="$H" PATH="$BIN:/usr/bin:/bin:/usr/sbin:/sbin" CUBASE_MCP_CONNECT_ONLY_PATH=1 CUBASE_MCP_CONNECT_APPS="$H/Apps" \
        CUBASE_MCP_CONNECT_BRIDGE="$BRIDGE" CUBASE_MCP_CONNECT_SKILLS="$SKILLS" CUBASE_MCP_CONNECT_TIMEOUT="${TIMEOUT:-30}" \
        bash "$SCRIPT" "$@" >"$T/out" 2>&1
}
jsonget() { # file, a JavaScript path such as .preferences.theme
    /usr/bin/osascript -l JavaScript -e 'function run(a){const o=JSON.parse($.NSString.stringWithContentsOfFileEncodingError(a[0],4,null).js);return String(new Function("o","return o"+a[1])(o))}' "$1" "$2" 2>/dev/null
}
settings_kept() { [ "$(jsonget "$(CONF)" .preferences.theme)" = dark ] && [ "$(jsonget "$(CONF)" .preferences.at)" = 1797872446776 ] && [ "$(jsonget "$(CONF)" .coworkUserFilesPath)" = /x ]; }
REC() { echo "$H/Library/Application Support/cubase-mcp/installer-connections"; }
calls() { grep -c "mcp $1" "$T/calls"; }

newhome single
check "choose Claude Code alone" RUN connect claude-code
check "selecting one assistant runs only its registration" test "$(calls add)" = 1
check "selected client recorded" grep -qx claude-code "$(REC)"
check "other desktop app untouched" test ! -f "$(CONF)"
check "no Codex registration" test ! -e "$H/.codex/config.toml"

# 1. a fresh user with every assistant; Claude Desktop's file holds the app's own settings
newhome 1
printf '{\n  "preferences": {"theme": "dark", "at": 1797872446776},\n  "coworkUserFilesPath": "/x"\n}\n' >"$(CONF)"
check "connect: runs" RUN connect
check "Codex, Antigravity, Gemini CLI and Claude Code got the server through their own command" \
    test "$(calls add)" = 4
check "... with the local URL" grep -q "codex mcp add cubase-mcp --url http://127.0.0.1:7720/mcp" "$T/calls"
check "Claude Desktop got the installed bridge" test "$(jsonget "$(CONF)" '.mcpServers["cubase-mcp"].command')" = "$BRIDGE"
check "... and kept its own settings" settings_kept
check "the skills are linked for Codex/Antigravity/Gemini and for Claude Code" \
    bash -c "[ -L '$H/.agents/skills/cubase-mixing' ] && [ -L '$H/.claude/skills/cubase-songwriting' ]"
check "everything added is recorded" bash -c "for c in codex antigravity gemini-cli claude-code claude-desktop skills-agents skills-claude; do grep -qx \$c '$(REC)' || exit 1; done"
check "the output says to restart Claude Desktop" grep -q "restart Claude Desktop" "$T/out"

# 2. running it again adds nothing twice
check "connect again: runs" RUN connect
check "... no second add" test "$(calls add)" = 4
check "... one entry in Codex" test "$(grep -c 'mcp_servers.cubase-mcp' "$H/.codex/config.toml")" = 1

# 3. disconnect takes it all back, Claude Desktop's settings stay
check "disconnect: runs" RUN disconnect
check "... each assistant through its own remove" test "$(calls remove)" = 4
check "... Codex has no entry any more" bash -c "! grep -q mcp_servers.cubase-mcp '$H/.codex/config.toml'"
check "... Claude Desktop's entry is gone" test "$(jsonget "$(CONF)" '.mcpServers["cubase-mcp"]')" = undefined
check "... its settings are still there" settings_kept
check "... the skill links are gone, the record too" bash -c "[ ! -e '$H/.agents/skills/cubase-mixing' ] && [ ! -L '$H/.claude/skills/cubase-songwriting' ] && [ ! -e '$(REC)' ]"

# 4. existing entries are the user's: left alone, and disconnect does not touch them
newhome 4
mkdir -p "$H/.codex" "$H/.agents/skills/cubase-mixing"
printf '[mcp_servers.cubase-mcp]\nurl = "http://127.0.0.1:9999/mcp"\n' >"$H/.codex/config.toml"
echo '{"mcpServers": {"cubase-mcp": {"command": "/somewhere/else"}}}' >"$(CONF)"
check "connect with existing entries: runs" RUN connect
check "... Codex is not asked again" bash -c "! grep -q '^codex mcp add' '$T/calls'"
check "... Claude Desktop keeps the user's entry" test "$(jsonget "$(CONF)" '.mcpServers["cubase-mcp"].command')" = /somewhere/else
check "... a skill folder of the same name that is not our link stays" bash -c "[ -d '$H/.agents/skills/cubase-mixing' ] && [ ! -L '$H/.agents/skills/cubase-mixing' ]"
check "... neither is recorded" bash -c "! grep -qxE 'codex|claude-desktop' '$(REC)'"
check "disconnect: runs" RUN disconnect
check "... the user's entries are still there" bash -c "grep -q 9999 '$H/.codex/config.toml' && [ \"\$(/usr/bin/osascript -l JavaScript -e 'function run(a){return JSON.parse(\$.NSString.stringWithContentsOfFileEncodingError(a[0],4,null).js).mcpServers[\"cubase-mcp\"].command}' '$(CONF)')\" = /somewhere/else ]"

# 5. the plugin brings server and skills: no entry and no second set of skills
newhome 5
mkdir -p "$H/.codex"
printf '[plugins."cubase-mcp@cubase-mcp"]\nenabled = true\n' >"$H/.codex/config.toml"
check "connect with the Codex plugin: runs" RUN connect
check "... Codex still gets the server (a plugin shows only 64 KB of tools)" bash -c "grep -q '^codex mcp add' '$T/calls' && grep -q 'its skills stay' '$T/out'"
check "... and it is recorded" grep -qx codex "$(REC)"
check "... no skill links in ~/.agents/skills next to the plugin's" test ! -e "$H/.agents/skills/cubase-mixing"
check "... Claude Code still gets its links" test -L "$H/.claude/skills/cubase-mixing"

# 6. a command that hangs (waits for a sign-in) does not hold up the installation
newhome 6
START=$(date +%s)
HANG=agy TIMEOUT=2 RUN connect; END=$(date +%s)
check "a hanging command is stopped after its time" test $((END - START)) -lt 15
check "... the others are connected all the same" bash -c "grep -qx codex '$(REC)' && grep -qx claude-code '$(REC)'"
check "... and it says what it could not do" grep -q "Antigravity and Gemini for Mac did not take the server" "$T/out"

# 7. a broken Claude Desktop file is not touched
newhome 7
printf '{ "preferences": ' >"$(CONF)"
SUM=$(shasum "$(CONF)")
check "a broken Claude Desktop file: runs" RUN connect
check "... the file is unchanged" test "$(shasum "$(CONF)")" = "$SUM"
check "... and it says so" grep -q "Claude Desktop did not take the server" "$T/out"

# 8. no assistant at all
H="$T/home8"; mkdir -p "$H"; : >"$T/calls"
check "nobody to connect: runs" bash -c "HOME='$H' PATH=/usr/bin:/bin CUBASE_MCP_CONNECT_ONLY_PATH=1 CUBASE_MCP_CONNECT_APPS='$H/none' bash '$SCRIPT' connect >'$T/out' 2>&1"
check "... and points to the menu bar app" grep -q "no supported assistant found" "$T/out"

# 9. the .pkg postinstall for the component "connect" runs it for the user
newhome 9
check "postinstall (connect): runs" env HOME="$H" PATH="$BIN:/usr/bin:/bin" CUBASE_MCP_CONNECT_ONLY_PATH=1 CUBASE_MCP_CONNECT_APPS="$H/none" CUBASE_MCP_PKG_COMPONENT=connect CUBASE_MCP_PKG_HOME="$H" \
    CUBASE_MCP_PKG_ROOT="$T/nosuchroot" CUBASE_MCP_CONNECT_BRIDGE="$BRIDGE" CUBASE_MCP_CONNECT_SKILLS="$SKILLS" \
    bash "$ROOT/packaging/pkg-scripts/postinstall"
check "... Codex is connected" grep -qx codex "$(REC)"

# 10. status (the menu bar app's list) changes nothing and says per assistant what it has
newhome 10
check "status before connecting: runs" RUN status
check "... every assistant is installed, none connected" test "$(grep -c $'\tnot-connected$' "$T/out")" = 5
check "... and nothing was called" test ! -s "$T/calls"
check "... no record" test ! -e "$(REC)"
RUN connect
check "status after connecting: runs" RUN status
check "... all five connected" test "$(grep -c $'\tconnected$' "$T/out")" = 5
mkdir -p "$H/.gemini/extensions/cubase-mcp"
sed -i '' '/cubase-mcp/d' "$H/.gemini/settings.json"
check "... a plugin alone counts as connected for Gemini CLI" bash -c "RUN() { :; }; HOME='$H' PATH='$BIN:/usr/bin:/bin' CUBASE_MCP_CONNECT_ONLY_PATH=1 CUBASE_MCP_CONNECT_APPS='$H/Apps' bash '$SCRIPT' status | grep -q $'^status\tgemini-cli\tGemini CLI\tplugin$'"
H="$T/home10b"; mkdir -p "$H"
check "... nothing installed: every assistant not-installed" bash -c "HOME='$H' PATH=/usr/bin:/bin CUBASE_MCP_CONNECT_ONLY_PATH=1 CUBASE_MCP_CONNECT_APPS='$H/none' bash '$SCRIPT' status | grep -c $'\tnot-installed$' | grep -qx 5"

echo
echo "$FAIL failure(s)"
[ "$FAIL" = 0 ]
