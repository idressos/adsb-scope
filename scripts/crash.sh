#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Ioannis Dressos
# SPDX-License-Identifier: Apache-2.0
#
# Explain the last crash stored on a board, with source lines. Usage: scripts/crash.sh [PORT]
# Needs the build that crashed: compare the "firmware" in logs/log.txt with the current one.
set -euo pipefail
. "$(dirname "${BASH_SOURCE[0]}")/common.sh"
detect_platform
find_port "${1:-}"
load_idf
PORT="$(python "$REPO_ROOT/scripts/configure.py" --port "$PORT" bootloader)" || die "the board did not enter its bootloader"
cd "$FIRMWARE_DIR"
idf.py -p "$PORT" coredump-info
