#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Johann-Peter Hartmann
# Use the repository's hooks (.githooks): pre-commit runs scripts/precommit.sh on the staged files, pre-push
# builds and runs the offline tests (scripts/prepush.sh). Undo with: git config --unset core.hooksPath
set -e
cd "$(git rev-parse --show-toplevel)"
git config core.hooksPath .githooks
echo "hooks installed: $(git config core.hooksPath)"
