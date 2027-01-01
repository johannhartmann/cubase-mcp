#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Johann-Peter Hartmann
#
# Runs every test that needs no Cubase against a build and writes one log per suite:
#   scripts/ci_tests.sh [build-dir] [results-dir] [port] [all|product|inventory|evaluation|fast]
# ABI resolver, the scratch-project guard, music analysis, then protocol, audio, stdio bridge, access-mode, events and
# robustness (hostile input) tests, and the media, render-variation and audition tests
# against the test host (the access and media tests start their own hosts on port+1 and port+5 with a temporary HOME).
set -uo pipefail
BUILD="${1:-build}"; OUT="${2:-test-results}"; PORT="${3:-7799}"
BIN="$BUILD/bin/Release"
mkdir -p "$OUT"
FAILED=()
GROUP=product
PROFILE="${4:-all}"
case "$PROFILE" in all|product|evaluation|inventory|fast) ;; *) echo "Unknown test profile: $PROFILE" >&2; exit 2 ;; esac
printf 'group\tsuite\tresult\tseconds\n' >"$OUT/results.tsv"
run() { # run name command...
    local name="$1"; shift
    if [ "$PROFILE" = fast ]; then
        case "$name" in
            live_checks|profile_checks|sdk_test|abi_test|scratch_guard_test|music_test|unit_test|compat_table|windows_adapter_test|protocol_test|time_map|background_read) ;;
            *) return 0 ;;
        esac
    elif [ "$PROFILE" != all ] && [ "$PROFILE" != "$GROUP" ]; then return 0; fi
    local start=$SECONDS status
    echo "== $name"
    if "$@" 2>&1 | tee "$OUT/$name.log"; then status=pass; else status=fail; FAILED+=("$name"); fi
    printf '%s\t%s\t%s\t%s\n' "$GROUP" "$name" "$status" "$((SECONDS-start))" >>"$OUT/results.tsv"
}
run live_checks python3 tests/live_checks_test.py
run profile_checks python3 tests/profile_test.py
run time_map "$BIN/cubase-mcp-time-map-test"
run background_read "$BIN/cubase-mcp-background-read-test"
run sdk_test "$BIN/cubase-mcp-sdk-test"
run abi_test "$BIN/cubase-mcp-abi-test"
run scratch_guard_test python3 tests/scratch_guard_test.py
run connect_clients_test bash tests/connect_clients_test.sh
run music_test "$BIN/cubase-mcp-music-test"
run unit_test "$BIN/cubase-mcp-unit-test"
GROUP=inventory
run compat_table python3 scripts/check_compat_table.py
run windows_adapter_test python3 tests/windows/adapter_test.py
if [ "$PROFILE" != evaluation ] && [ "$PROFILE" != inventory ]; then
"$BIN/cubase-mcp-testhost" "$PORT" >"$OUT/testhost.log" 2>&1 &
HOST=$!
trap 'kill $HOST 2>/dev/null' EXIT
for _ in $(seq 50); do nc -z 127.0.0.1 "$PORT" 2>/dev/null && break; sleep 0.1; done
sleep 0.2
kill -0 $HOST 2>/dev/null || { echo "test host did not start:"; cat "$OUT/testhost.log"; exit 1; }
fi
# The checked-in reference includes debug tools; use a separate test host so
# the protocol suite can still verify those tools are hidden by default.
check_tool_docs() (
    local docs_port="$((PORT + 4))" docs_host plugins
    plugins="$(mktemp -d)"
    trap 'rm -rf "$plugins"' EXIT
    mkdir -p "$plugins/Omnivocal.vst3/Contents/MacOS"
    printf 'fixture, never loaded' >"$plugins/Omnivocal.vst3/Contents/MacOS/Omnivocal"
    CUBASE_MCP_TEST_PLUGIN_ROOT="$plugins" CUBASE_MCP_DEBUG=1 "$BIN/cubase-mcp-testhost" "$docs_port" >"$OUT/docs_testhost.log" 2>&1 &
    docs_host=$!
    trap 'kill "$docs_host" 2>/dev/null || true; rm -rf "$plugins"' EXIT
    for _ in $(seq 50); do nc -z 127.0.0.1 "$docs_port" 2>/dev/null && break; sleep 0.1; done
    kill -0 "$docs_host" 2>/dev/null || { cat "$OUT/docs_testhost.log"; return 1; }
    python3 scripts/contract_check.py --policies "$BIN/cubase-mcp-tool-schema-test" "http://127.0.0.1:$docs_port/mcp" >"$OUT/api-contract.txt" || { cat "$OUT/api-contract.txt"; return 1; }
    cat "$OUT/api-contract.txt"
    python3 scripts/gen_tool_docs.py "http://127.0.0.1:$docs_port/mcp" >"$OUT/generated_tools.md" &&
        diff -u docs/tools.md "$OUT/generated_tools.md"
)
run tool_docs check_tool_docs
GROUP=product
run lifecycle_test python3 tests/lifecycle_test.py "$BIN/cubase-mcp-testhost"
run optional_tools_test python3 tests/optional_tools_test.py "$BIN/cubase-mcp-testhost"
run protocol_test python3 tests/protocol_test.py "http://127.0.0.1:$PORT/mcp"
run audio_test python3 tests/audio_test.py "http://127.0.0.1:$PORT/mcp" "$BIN/cubase-mcp-testhost"
run stdio_test python3 tests/stdio_test.py "$BIN/cubase-mcp-stdio" "$PORT"
run access_test python3 tests/access_test.py "$BIN/cubase-mcp-testhost" "$BIN/cubase-mcp-stdio" "$((PORT + 1))"
run events_test python3 tests/events_test.py "$BIN/cubase-mcp-testhost" "$BIN/cubase-mcp-stdio" "$((PORT + 2))"
run robustness_test python3 tests/robustness_test.py "$BIN/cubase-mcp-testhost" "$((PORT + 3))"
run media_test python3 tests/media_test.py "$BIN/cubase-mcp-testhost" "$BIN/cubase-mcp-stdio" "$((PORT + 5))"
run edition_test python3 tests/edition_test.py "$BIN/cubase-mcp-testhost" "$((PORT + 7))"
run skills_test python3 tests/skills_test.py "$BIN/cubase-mcp-testhost" "$BIN/cubase-mcp-stdio" "$((PORT + 8))"
run listen_helper_test python3 tests/listen_helper_test.py
run production_skills_test python3 tests/production_skills_test.py
run song_tool_test python3 tests/song_tool_test.py
GROUP=evaluation
run listening_eval_test python3 tests/listening_eval_test.py
run audio_cleanup_test python3 tests/audio_cleanup_test.py
run routing_eval python3 tests/routing_eval.py check
run song_pilot_test python3 tests/song_pilot_test.py
run audio_delivery_test python3 tests/audio_delivery_test.py
echo
if [ ${#FAILED[@]} -eq 0 ]; then echo "$PROFILE suites passed"; else echo "failed: ${FAILED[*]}"; exit 1; fi
