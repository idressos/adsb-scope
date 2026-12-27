#!/usr/bin/env bash
# Serial monitor. Exit with Ctrl-]. Usage: scripts/monitor.sh [PORT]
set -euo pipefail
. "$(dirname "${BASH_SOURCE[0]}")/common.sh"
detect_platform
find_port "${1:-}"
load_idf
cd "$FIRMWARE_DIR"
exec idf.py -p "$PORT" monitor
