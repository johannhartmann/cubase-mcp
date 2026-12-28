#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Johann-Peter Hartmann
# Fast checks before a commit: the staged files (the default, as the pre-commit hook runs it) or every tracked
# file (--all, as CI runs it). Each check catches a kind of mistake that has broken CI or a release before:
# whitespace and conflict markers, invalid YAML in a workflow, shell or Python syntax, invalid JSON or plists,
# Agent Skills front matter, the compatibility table, and files that must never be committed.
#
#     scripts/precommit.sh          # staged files
#     scripts/precommit.sh --all    # every tracked file
#
# Install the hooks with scripts/install_hooks.sh. Skip once with git commit --no-verify.
set -u
cd "$(git rev-parse --show-toplevel)" || exit 2
ALL=0; [ "${1:-}" = "--all" ] && ALL=1
EMPTY=$(git hash-object -t tree /dev/null)
# third-party code and verbatim texts are left as they are
EXCLUDE=(':!third_party' ':!LICENSE' ':!docs/re/iid_names.txt')

if [ $ALL = 1 ]; then
    FILES=$(git ls-files -- . "${EXCLUDE[@]}")
else
    FILES=$(git diff --cached --name-only --diff-filter=ACMR -- . "${EXCLUDE[@]}")
fi
[ -n "$FILES" ] || exit 0
fails=0
fail() { echo "precommit: $*" >&2; fails=$((fails + 1)); }
pick() { echo "$FILES" | grep -E "$1" || true; }
PYTHON=python3
if ! "$PYTHON" -c 'import sys; sys.exit(sys.version_info.major != 3)' >/dev/null 2>&1; then
    PYTHON=python
    "$PYTHON" -c 'import sys; sys.exit(sys.version_info.major != 3)' >/dev/null 2>&1 || {
        echo "precommit: Python 3 is required" >&2; exit 1;
    }
fi

# whitespace errors and leftover conflict markers
if [ $ALL = 1 ]; then out=$(git diff --check "$EMPTY" -- . "${EXCLUDE[@]}")
else out=$(git diff --cached --check -- . "${EXCLUDE[@]}"); fi
[ -z "$out" ] || fail "whitespace or conflict markers:"$'\n'"$out"

# files that must never be in the repository: keys, certificates, Cubase projects, large binaries
while IFS= read -r f; do
    [ -f "$f" ] || continue
    case "$f" in
        *.p12|*.pem|*.key|*.cer|*.mobileprovision|.env|*/.env|*.cpr|*.bak|*.npr) fail "must not be committed: $f" ;;
    esac
    size=$(wc -c <"$f" | tr -d ' ')
    [ "$size" -le 2000000 ] || fail "larger than 2 MB: $f ($size bytes)"
done <<<"$FILES"

# YAML (workflows, issue forms): parses, and every workflow job has a runner (or calls a workflow) and steps that run something
yml=$(pick '\.ya?ml$')
if [ -n "$yml" ]; then
    if command -v ruby >/dev/null; then
        # shellcheck disable=SC2086
        out=$(ruby -ryaml -e '
            ARGV.each do |f|
              begin
                d = YAML.safe_load(File.read(f), aliases: true)
              rescue Exception => e
                puts "#{f}: #{e.message}"; next
              end
              next unless f.start_with?(".github/workflows/")
              unless d.is_a?(Hash) && (d.key?("on") || d.key?(true)) && d["jobs"].is_a?(Hash)
                puts "#{f}: a workflow needs on: and jobs:"; next
              end
              d["jobs"].each do |name, j|
                next puts("#{f}: job #{name} is not a mapping") unless j.is_a?(Hash)
                next if j.key?("uses")
                puts "#{f}: job #{name} has no runs-on" unless j.key?("runs-on")
                (j["steps"] || []).each_with_index do |s, i|
                  puts "#{f}: job #{name} step #{i + 1} has neither run nor uses" unless s.is_a?(Hash) && (s.key?("run") || s.key?("uses"))
                end
              end
            end' $yml)
        [ -z "$out" ] || fail "YAML:"$'\n'"$out"
    else
        echo "precommit: ruby not found, YAML not checked" >&2
    fi
fi

# shell scripts: syntax, by their own interpreter
while IFS= read -r f; do
    [ -f "$f" ] || continue
    first=$(head -1 "$f")
    case "$f:$first" in
        *.sh:*|*:'#!/bin/bash'*|*:'#!/usr/bin/env bash'*) bash -n "$f" 2>&1 || fail "bash syntax: $f" ;;
        *:'#!/bin/sh'*|*:'#!/usr/bin/env sh'*) sh -n "$f" 2>&1 || fail "sh syntax: $f" ;;
    esac
done <<<"$FILES"

# Python: syntax, without writing __pycache__
py=$(pick '\.py$')
if [ -n "$py" ]; then
    # shellcheck disable=SC2086
    "$PYTHON" - $py <<'PY' || fail "Python syntax"
import ast, sys
bad = 0
for f in sys.argv[1:]:
    try:
        ast.parse(open(f, encoding="utf-8").read(), f)
    except (SyntaxError, ValueError) as e:
        print(f"{f}: {e}", file=sys.stderr); bad = 1
sys.exit(bad)
PY
fi

# JSON and plists
js=$(pick '\.json$')
if [ -n "$js" ]; then
    # shellcheck disable=SC2086
    "$PYTHON" - $js <<'PY' || fail "JSON"
import json, sys
bad = 0
for f in sys.argv[1:]:
    try:
        json.load(open(f, encoding="utf-8"))
    except ValueError as e:
        print(f"{f}: {e}", file=sys.stderr); bad = 1
sys.exit(bad)
PY
fi
if command -v plutil >/dev/null; then
    for f in $(pick '\.plist$'); do plutil -lint -s "$f" || fail "plist: $f"; done
fi

# Agent Skills: front matter per the standard (name = folder, lowercase and hyphens, at most 64; a description of at most 1024)
sk=$(pick '^\.agents/skills/[^/]+/SKILL\.md$')
if [ -n "$sk" ]; then
    # shellcheck disable=SC2086
    "$PYTHON" - $sk <<'PY' || fail "Agent Skills front matter"
import os, re, sys
bad = 0
for f in sys.argv[1:]:
    text = open(f, encoding="utf-8").read()
    m = re.match(r"---\n(.*?)\n---\n", text, re.S)
    if not m:
        print(f"{f}: no front matter", file=sys.stderr); bad = 1; continue
    for line in m.group(1).splitlines():  # plain 'key: value' lines that mean the same to every YAML parser
        km = re.fullmatch(r"([a-z-]+): (\S.*)", line)
        if not km or ": " in km.group(2) or " #" in km.group(2) or km.group(2)[0] in "\"'[]{}>|*&!%#`@,?-" or km.group(2)[-1] in ": ":
            print(f"{f}: front matter must be plain 'key: value' lines without ': ' or ' #' in the value: {line[:80]}", file=sys.stderr); bad = 1
    fields, key = {}, None
    for line in m.group(1).splitlines():
        km = re.match(r"([A-Za-z_-]+):\s*(.*)", line)
        if km:
            key = km.group(1); fields[key] = km.group(2).strip()
        elif key and line.startswith((" ", "\t")):
            fields[key] += " " + line.strip()
    name, desc = fields.get("name", ""), fields.get("description", "").strip(">|- ").strip()
    folder = os.path.basename(os.path.dirname(f))
    if name != folder:
        print(f"{f}: name {name!r} is not the folder name {folder!r}", file=sys.stderr); bad = 1
    if not re.fullmatch(r"[a-z0-9]+(-[a-z0-9]+)*", name) or len(name) > 64:
        print(f"{f}: name must be lowercase words joined by hyphens, at most 64 characters", file=sys.stderr); bad = 1
    if not desc or len(desc) > 1024:
        print(f"{f}: description missing or longer than 1024 characters ({len(desc)})", file=sys.stderr); bad = 1
sys.exit(bad)
PY
fi

# the compatibility table must match the builds the extension reports
if [ $ALL = 1 ] || echo "$FILES" | grep -qE '^(source/verified_builds\.h|docs/compatibility\.md)$'; then
    "$PYTHON" scripts/check_compat_table.py >/dev/null || fail "docs/compatibility.md does not match source/verified_builds.h (scripts/check_compat_table.py)"
fi

if [ $fails -gt 0 ]; then
    echo "precommit: $fails check(s) failed" >&2
    exit 1
fi
exit 0
