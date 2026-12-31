#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Ioannis Dressos
# SPDX-License-Identifier: Apache-2.0
#
# Build the firmware. Extra arguments go to idf.py, e.g. scripts/build.sh size
set -euo pipefail
. "$(dirname "${BASH_SOURCE[0]}")/common.sh"
detect_platform
load_idf
ensure_signing_key
cd "$FIRMWARE_DIR"
idf.py build "$@"
