#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Johann-Peter Hartmann
# Before a push: build, then the offline tests CI runs on the Mac (scripts/ci_tests.sh: unit, protocol, audio,
# stdio bridge, events, robustness, media, generated tool reference, listening helpers). A few minutes.
# Packaging and the installer test stay in CI. Skip once with git push --no-verify, or CUBASE_MCP_SKIP_PREPUSH=1.
set -eo pipefail
[ "${CUBASE_MCP_SKIP_PREPUSH:-}" = 1 ] && { echo "prepush: skipped (CUBASE_MCP_SKIP_PREPUSH=1)"; exit 0; }
cd "$(git rev-parse --show-toplevel)"
if [ "${1:-}" = --refs ] && python3 scripts/ci_paths.py --pre-push; then
    echo "Website-only push: checking files without building the plug-in"
    exec scripts/precommit.sh --all
fi
scripts/precommit.sh --all
# The regression profile always builds and only reuses an identical complete
# local offline run. CI and full-profile runs always run fresh.
exec python3 scripts/test_profile.py regression --port "${CUBASE_MCP_PREPUSH_PORT:-7761}"
