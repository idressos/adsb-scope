#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Ioannis Dressos
# SPDX-License-Identifier: Apache-2.0
#
# Download the aircraft and airline databases. Re-run now and then to refresh.
set -euo pipefail
. "$(dirname "${BASH_SOURCE[0]}")/common.sh"
data="$REPO_ROOT/server/data"
mkdir -p "$data"
trap 'rm -f "$data"/*.partial' EXIT

fetch() {
    curl -fsSL --retry 3 -o "$data/$1.partial" "https://github.com/wiedehopf/tar1090-db/raw/refs/heads/$2"
    gzip -t "$data/$1.partial" || die "$1: the download is damaged"
    mv "$data/$1.partial" "$data/$1"
    info "saved $data/$1"
}
fetch aircraft.csv.gz csv/aircraft.csv.gz
fetch airlines.js.gz master/db/operators.js
