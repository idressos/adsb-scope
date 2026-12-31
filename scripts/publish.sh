#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Ioannis Dressos
# SPDX-License-Identifier: Apache-2.0
#
# Build, and offer the result to boards through the server on this computer.
set -euo pipefail
. "$(dirname "${BASH_SOURCE[0]}")/common.sh"
"$REPO_ROOT/scripts/build.sh"
dest="$REPO_ROOT/server/data/firmware.bin"
mkdir -p "$(dirname "$dest")"
cp "$FIRMWARE_DIR/build/adsb_scope.bin" "$dest.partial"
mv "$dest.partial" "$dest"
info "published. Boards look once an hour; scripts/configure.py update makes one look now."
