#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Ioannis Dressos
# SPDX-License-Identifier: Apache-2.0
#
# Set up an RTL-SDR stick on this computer as the source of aircraft. Ubuntu and Debian.
#
#   scripts/setup-receiver.sh            install and start; safe to repeat
#   scripts/setup-receiver.sh pause      free the stick, to use it for something else
#   scripts/setup-receiver.sh resume     back to aircraft
set -euo pipefail
. "$(dirname "${BASH_SOURCE[0]}")/common.sh"
detect_platform
[ "$PLATFORM" = linux ] || die "this needs Linux"

JSON=/run/readsb/aircraft.json
CONFIG="$REPO_ROOT/server/config/config.yaml"

case "${1:-}" in
    pause)
        sudo systemctl stop readsb
        info "the stick is free. In combined mode the online source carries on alone."
        exit ;;
    resume)
        sudo systemctl start readsb
        info "receiving aircraft again. The server notices within about ten seconds."
        exit ;;
    "") ;;
    *) die "usage: scripts/setup-receiver.sh [pause|resume]" ;;
esac

command -v apt-get >/dev/null || die "apt-get not found. Install readsb by hand."
# 0bda:2838 and 0bda:2832 are the RTL2832U chip in every RTL-SDR stick.
[[ "$(lsusb)" =~ 0bda:283[28] ]] || die "no RTL-SDR stick found. Is it plugged in?"

[ -f "$CONFIG" ] || die "server/config/config.yaml is missing. Copy config.example.yaml and set home."
# shellcheck disable=SC2016
home="$(cd "$REPO_ROOT/server" && node -e '
    const { home } = require("yaml").parse(require("fs").readFileSync(process.argv[1], "utf8"));
    console.log(`--lat ${Number(home.lat)} --lon ${Number(home.lon)}`);' "$CONFIG")"

info "installing readsb"
sudo apt-get install -y readsb rtl-sdr

# The packaged settings open five network ports on every interface. Nothing here needs them:
# the server reads the file. Knowing where it stands helps readsb to decode positions.
info "writing /etc/default/readsb"
[ -f /etc/default/readsb.orig ] || sudo cp /etc/default/readsb /etc/default/readsb.orig
sudo tee /etc/default/readsb >/dev/null <<CONF
# Written by adsb-scope/scripts/setup-receiver.sh. The packaged version is in readsb.orig.
RECEIVER_OPTIONS="--device-type rtlsdr --gain auto $home"
DECODER_OPTIONS="--max-range 450 --write-json-every 1"
NET_OPTIONS=""
JSON_OPTIONS="--json-location-accuracy 1"
CONF

# Linux takes these sticks for television receivers. readsb can push that driver aside, but
# it is better not to have the two compete.
sudo systemctl stop readsb
echo "blacklist dvb_usb_rtl28xxu" | sudo tee /etc/modprobe.d/adsb-scope-rtlsdr.conf >/dev/null
if [[ "$(lsmod)" == *dvb_usb_rtl28xxu* ]]; then
    sudo modprobe -r dvb_usb_rtl28xxu 2>/dev/null || info "the TV driver is still loaded; it will be gone after the next restart"
fi
# The package lets readsb use the stick by a rule that counts only when it is plugged in.
# Apply it to the one that is already there.
sudo udevadm control --reload-rules
sudo udevadm trigger --action=add --subsystem-match=usb --attr-match=idVendor=0bda --settle
sudo systemctl enable readsb >/dev/null 2>&1
sudo systemctl start readsb

# After a failed start, readsb tries again every 15 seconds.
info "waiting for the stick"
for _ in $(seq 45); do
    [ -f "$JSON" ] && break
    sleep 1
done
[ -f "$JSON" ] || die "readsb cannot use the stick. Unplug it, plug it into another USB port and run this again. Details: journalctl -u readsb -n 20"
info "listening for 30 seconds"
sleep 30
# shellcheck disable=SC2016
node -e '
    const { messages, aircraft } = JSON.parse(require("fs").readFileSync(process.argv[1], "utf8"));
    const placed = aircraft.filter((a) => a.lat !== undefined).length;
    console.log(`==> ${messages} messages, ${aircraft.length} aircraft heard, ${placed} of them with a position`);
    if (messages === 0) console.log("    Nothing heard. Check the antenna, and try it at a window with open sky.");' "$JSON"
info "to use it, set this under sources in server/config/config.yaml:"
cat <<'MSG'

  use: combined          # what the stick hears, and the online source for the rest
  local:
    url: "file:///run/readsb/aircraft.json"
MSG
