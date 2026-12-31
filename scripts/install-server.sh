#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Ioannis Dressos
# SPDX-License-Identifier: Apache-2.0
#
# Run the server in the background from now on, starting with this computer. Linux only.
# To undo: systemctl --user disable --now adsb-shaper
set -euo pipefail
. "$(dirname "${BASH_SOURCE[0]}")/common.sh"
detect_platform
[ "$PLATFORM" = linux ] || die "this uses systemd. On macOS, run: make server"
SERVER="$REPO_ROOT/server"
NODE="$(command -v node)" || die "node is not installed"
[ -f "$SERVER/config/config.yaml" ] || die "server/config/config.yaml is missing. Copy config.example.yaml and set home."
[ -d "$SERVER/node_modules" ] || (cd "$SERVER" && npm ci)

UNIT="$HOME/.config/systemd/user/adsb-shaper.service"
if ! systemctl --user is-active --quiet adsb-shaper && pgrep -u "$(id -u)" -f 'node src/main\.js$' >/dev/null; then
    die "a server is already running in a terminal. Stop it with Ctrl-C first."
fi
mkdir -p "$(dirname "$UNIT")"
sed -e "s|@SERVER@|$SERVER|" -e "s|@NODE@|$NODE|" "$SERVER/systemd/adsb-shaper.service" > "$UNIT"
systemctl --user daemon-reload
systemctl --user enable adsb-shaper >/dev/null 2>&1
systemctl --user restart adsb-shaper

# Without this it would wait for you to log in.
loginctl enable-linger "$USER" 2>/dev/null || warn "it will start when you log in, not before. To change that: sudo loginctl enable-linger $USER"

sleep 2
systemctl --user is-active --quiet adsb-shaper || die "it did not start. See: journalctl --user -u adsb-shaper -n 20"
info "running. Log: journalctl --user -u adsb-shaper -f"
