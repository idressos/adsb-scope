#!/usr/bin/env bash
# Download the aircraft database (registration, type, owner). Re-run now and then to refresh.
set -euo pipefail
. "$(dirname "${BASH_SOURCE[0]}")/common.sh"
url="https://github.com/wiedehopf/tar1090-db/raw/refs/heads/csv/aircraft.csv.gz"
dest="$REPO_ROOT/server/data/aircraft.csv.gz"
mkdir -p "$(dirname "$dest")"
trap 'rm -f "$dest.partial"' EXIT
curl -fsSL --retry 3 -o "$dest.partial" "$url"
gzip -t "$dest.partial" || die "download is damaged"
mv "$dest.partial" "$dest"
info "saved $dest"
