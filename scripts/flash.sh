#!/usr/bin/env bash
# Build, then flash. The port is detected unless given: scripts/flash.sh [PORT]
set -euo pipefail
. "$(dirname "${BASH_SOURCE[0]}")/common.sh"
detect_platform
find_port "${1:-}"
load_idf
cd "$FIRMWARE_DIR"
idf.py build
if ! idf.py -p "$PORT" flash; then
    cat >&2 <<'MSG'

error: flashing failed. If the board is unresponsive over USB:
  1. Unplug it.
  2. Hold BOOT and plug it back in, then release BOOT.
  3. Run this script again. Press PWR or replug afterwards to start the firmware.
MSG
    exit 1
fi
