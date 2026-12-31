# SPDX-FileCopyrightText: 2026 Ioannis Dressos
# SPDX-License-Identifier: Apache-2.0
#
# shellcheck shell=bash disable=SC2034
# Shared helpers. Sourced, not executed.
# Must stay compatible with bash 3.2, which is what macOS ships.

IDF_VERSION="v6.1.1"
IDF_DIR="${ADSB_IDF_DIR:-$HOME/esp/esp-idf-$IDF_VERSION}"
REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
FIRMWARE_DIR="$REPO_ROOT/firmware"
IDF_CHIP="esp32s3"

info() { printf '==> %s\n' "$*"; }
warn() { printf 'warning: %s\n' "$*" >&2; }
die()  { printf 'error: %s\n' "$*" >&2; exit 1; }

detect_platform() {
    case "$(uname -s)" in
        Linux)  PLATFORM=linux ;;
        Darwin) PLATFORM=macos ;;
        *)      die "unsupported platform: $(uname -s) (need Linux or macOS)" ;;
    esac
}

load_idf() {
    [ -f "$IDF_DIR/export.sh" ] || die "ESP-IDF $IDF_VERSION not found at $IDF_DIR. Run scripts/setup.sh first."
    # An IDF_PATH inherited from another install would win over ours.
    unset IDF_PATH IDF_PYTHON_ENV_PATH
    # export.sh is not written for errexit or nounset.
    set +eu
    # shellcheck disable=SC1091
    . "$IDF_DIR/export.sh" >/dev/null
    local rc=$?
    set -eu
    if [ "$rc" -ne 0 ] || ! command -v idf.py >/dev/null; then
        die "could not load ESP-IDF from $IDF_DIR. Re-run scripts/setup.sh."
    fi
}

# Firmware is signed so that the board can tell our updates from anyone else's.
ensure_signing_key() {
    local key="$FIRMWARE_DIR/signing_key.pem"
    [ -f "$key" ] && return
    info "making a signing key: $key"
    info "keep a private copy. Without it, boards can only be updated by cable."
    espsecure generate-signing-key --version 2 --scheme rsa3072 "$key" >/dev/null
    chmod 600 "$key"
}

# True when a Linux tty belongs to an Espressif USB device (VID 303a).
is_espressif_tty() {
    local dir
    dir="$(cd "/sys/class/tty/$(basename "$1")/device" 2>/dev/null && pwd -P)" || return 1
    while [ "$dir" != "/" ]; do
        if [ -f "$dir/idVendor" ]; then
            [ "$(cat "$dir/idVendor")" = "303a" ]
            return
        fi
        dir="$(dirname "$dir")"
    done
    return 1
}

no_port_help() {
    cat >&2 <<'MSG'
error: no board found.

  - Check that the USB cable carries data, not just power.
  - Recovery: unplug the board, hold BOOT, plug it back in while still holding,
    then release. It starts in the ROM bootloader, which always enumerates.
  - Or name the port yourself: scripts/flash.sh /dev/ttyACM0
MSG
    exit 1
}

# Sets PORT from $1, or by detection. Refuses to guess between several boards.
find_port() {
    if [ -n "${1:-}" ]; then
        [ -e "$1" ] || die "no such port: $1"
        PORT="$1"
    else
        local p found="" count=0
        if [ "$PLATFORM" = linux ]; then
            for p in /dev/ttyACM* /dev/ttyUSB*; do
                [ -e "$p" ] || continue
                # ttyUSB is an external UART bridge, so its vendor is not Espressif.
                case "$p" in /dev/ttyACM*) is_espressif_tty "$p" || continue ;; esac
                found="$found $p"; count=$((count + 1))
            done
        else
            for p in /dev/cu.usbmodem*; do
                [ -e "$p" ] || continue
                found="$found $p"; count=$((count + 1))
            done
        fi
        [ "$count" -gt 0 ] || no_port_help
        [ "$count" -eq 1 ] || die "several candidate ports:$found. Pass the one you want as an argument."
        PORT="${found# }"
    fi
    if [ ! -r "$PORT" ] || [ ! -w "$PORT" ]; then
        if [ "$PLATFORM" = linux ]; then
            die "no permission on $PORT. Run: sudo usermod -aG dialout \"\$USER\", then log out and back in."
        fi
        die "no permission on $PORT"
    fi
    info "port: $PORT"
}
