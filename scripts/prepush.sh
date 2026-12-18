#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Johann-Peter Hartmann
# Before a push: build, then the offline tests CI runs on the Mac (scripts/ci_tests.sh: unit, protocol, audio,
# stdio bridge, events, robustness, media, generated tool reference, listening helpers). A few minutes.
# Packaging and the installer test stay in CI. Skip once with git push --no-verify, or CUBASE_MCP_SKIP_PREPUSH=1.
set -eo pipefail
[ "${CUBASE_MCP_SKIP_PREPUSH:-}" = 1 ] && { echo "prepush: skipped (CUBASE_MCP_SKIP_PREPUSH=1)"; exit 0; }
cd "$(git rev-parse --show-toplevel)"
scripts/precommit.sh --all
[ -f build/CMakeCache.txt ] || cmake -S . -B build -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build build --config Release -j 4 >/dev/null
out=$(mktemp -d "${TMPDIR:-/tmp}/cubase-mcp-prepush.XXXXXX")
port=${CUBASE_MCP_PREPUSH_PORT:-7761}
if scripts/ci_tests.sh build "$out" "$port" >"$out/ci.log" 2>&1; then
    echo "prepush: offline tests passed"
    rm -rf "$out"
else
    grep -E 'FAIL|failed' "$out/ci.log" | tail -20 >&2 || true
    echo "prepush: offline tests failed; the log is $out/ci.log" >&2
    exit 1
fi
