#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Johann-Peter Hartmann
# Puts the plugin package (scripts/build_plugin.py) into github.com/johannhartmann/cubase-mcp-plugin: one commit with
# what changed, pushed with your own git login. docs/release.md says when.
#
#   scripts/publish_plugin.sh [--dry-run] [--no-tag]
#
# --dry-run only shows the changes. --no-tag leaves out the tag vX.Y.Z (before the version is released).
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
REPO="${CUBASE_MCP_PLUGIN_REPO:-https://github.com/johannhartmann/cubase-mcp-plugin.git}"
DRY=0 TAG=1
for a in "$@"; do
    case "$a" in --dry-run) DRY=1 ;; --no-tag) TAG=0 ;; *) echo "usage: $0 [--dry-run] [--no-tag]" >&2; exit 2 ;; esac
done
cd "$ROOT"
[ -z "$(git status --porcelain -- .agents/skills packaging/plugin packaging/icons/icon.png docs/images/logo/E4-white.svg scripts/build_plugin.py CMakeLists.txt LICENSE NOTICE)" ] || {
    echo "Uncommitted changes in what the plugin is built from; commit them first." >&2; exit 1; }
VERSION="$(sed -nE 's/^project\(CubaseMCP VERSION ([0-9.]+).*/\1/p' CMakeLists.txt)"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
python3 scripts/build_plugin.py "$WORK/new"
git clone -q "$REPO" "$WORK/repo" 2>/dev/null || { echo "Could not clone $REPO" >&2; exit 1; }
cd "$WORK/repo"
git symbolic-ref HEAD refs/heads/main
if [ "$TAG" = 1 ] && git rev-parse -q --verify "refs/tags/v$VERSION" >/dev/null; then
    echo "v$VERSION is already published there." >&2; exit 1
fi
# the package is the whole repository: what it no longer has goes away
find . -mindepth 1 -maxdepth 1 ! -name .git -exec rm -rf {} +
cp -R "$WORK/new/." .
git config user.name "$(git -C "$ROOT" config user.name)"
git config user.email "$(git -C "$ROOT" config user.email)"
git add -A
git diff --cached --stat | tail -40
[ "$DRY" = 0 ] || { echo "Dry run: nothing was pushed."; exit 0; }
git diff --cached --quiet || git commit -q -m "MCP for Cubase $VERSION (johannhartmann/cubase-mcp@$(git -C "$ROOT" rev-parse --short HEAD))"
if [ "$TAG" = 1 ]; then
    git tag -a "v$VERSION" -m "MCP for Cubase $VERSION"
    git push -q --atomic origin main "refs/tags/v$VERSION"
else
    git push -q origin main
fi
echo "Published: $REPO"
