#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Ioannis Dressos
# SPDX-License-Identifier: Apache-2.0
#
# Build, then flash. The port is detected unless given: scripts/flash.sh [PORT]
set -euo pipefail
. "$(dirname "${BASH_SOURCE[0]}")/common.sh"
detect_platform
find_port "${1:-}"
load_idf
ensure_signing_key
cd "$FIRMWARE_DIR"
idf.py build
# Running firmware uses the USB port for its drive and console, so ask it to hand over.
# A plain serial adapter (ttyUSB) resets the board by itself.
case "$PORT" in
    /dev/ttyUSB*) ;;
    *)
        if ROM_PORT="$(python "$REPO_ROOT/scripts/configure.py" --port "$PORT" bootloader)"; then
            PORT="$ROM_PORT"
        else
            warn "the firmware did not respond, trying to flash anyway"
        fi ;;
esac
if ! idf.py -p "$PORT" flash; then
    cat >&2 <<'MSG'

error: flashing failed. If the board is unresponsive over USB:
  1. Unplug it.
  2. Hold BOOT and plug it back in, then release BOOT.
  3. Run this script again. Press PWR or replug afterwards to start the firmware.
MSG
    exit 1
fi
