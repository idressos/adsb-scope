#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Ioannis Dressos
# SPDX-License-Identifier: Apache-2.0
#
# Show the board's log. Usage: scripts/monitor.sh [PORT]
# Reads the firmware's console, or the chip's own debug port if that is what is connected.
set -euo pipefail
. "$(dirname "${BASH_SOURCE[0]}")/common.sh"
detect_platform
find_port "${1:-}"
load_idf
if python "$REPO_ROOT/scripts/configure.py" --port "$PORT" status >/dev/null 2>&1; then
    exec python "$REPO_ROOT/scripts/configure.py" --port "$PORT" logs
fi
cd "$FIRMWARE_DIR"
exec idf.py -p "$PORT" monitor
