#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Ioannis Dressos
# SPDX-License-Identifier: Apache-2.0
#
# Install the firmware toolchain. Idempotent: safe to re-run at any time.
#
#   scripts/setup.sh                  everything
#   scripts/setup.sh --no-packages    skip apt/brew and udev (never uses sudo)
set -euo pipefail
. "$(dirname "${BASH_SOURCE[0]}")/common.sh"
detect_platform

PACKAGES=1
case "${1:-}" in
    "") ;;
    --no-packages) PACKAGES=0 ;;
    *) die "usage: scripts/setup.sh [--no-packages]" ;;
esac

UDEV_SRC="$REPO_ROOT/scripts/udev/60-adsb-scope.rules"
UDEV_DST="/etc/udev/rules.d/60-adsb-scope.rules"

linux_packages() {
    command -v apt-get >/dev/null || die "apt-get not found. Install the packages by hand, then use --no-packages."
    local p missing=""
    for p in git wget flex bison gperf python3 python3-pip python3-venv cmake ninja-build \
             ccache libffi-dev libssl-dev dfu-util libusb-1.0-0; do
        [ "$(dpkg-query -W -f='${db:Status-Status}' "$p" 2>/dev/null || true)" = installed ] || missing="$missing $p"
    done
    if [ -n "$missing" ]; then
        info "installing:$missing"
        sudo apt-get update
        # shellcheck disable=SC2086
        sudo apt-get install -y $missing
    else
        info "system packages already present"
    fi
    if ! cmp -s "$UDEV_SRC" "$UDEV_DST"; then
        info "installing udev rule $UDEV_DST"
        sudo install -m 0644 "$UDEV_SRC" "$UDEV_DST"
        sudo udevadm control --reload-rules
        sudo udevadm trigger --subsystem-match=tty
    fi
}

macos_packages() {
    command -v brew >/dev/null || die "Homebrew not found. Install it from https://brew.sh, then re-run."
    xcode-select -p >/dev/null 2>&1 || die "Xcode command line tools missing. Run: xcode-select --install"
    local p
    for p in cmake ninja dfu-util ccache python3 libusb; do
        brew list --versions "$p" >/dev/null 2>&1 || brew install "$p"
    done
}

if [ "$PACKAGES" -eq 1 ]; then
    "${PLATFORM}_packages"
else
    info "skipping system packages"
fi

python3 -c 'import sys; sys.exit(sys.version_info < (3, 10))' \
    || die "ESP-IDF $IDF_VERSION needs Python 3.10 or newer, found $(python3 --version 2>&1). On macOS, put Homebrew's python3 first in PATH."

# A clone interrupted part-way must not look finished, so clone aside and rename.
if [ ! -d "$IDF_DIR" ]; then
    info "cloning ESP-IDF $IDF_VERSION into $IDF_DIR"
    mkdir -p "$(dirname "$IDF_DIR")"
    rm -rf "$IDF_DIR.partial"
    git -c advice.detachedHead=false clone --depth 1 --branch "$IDF_VERSION" \
        --recurse-submodules --shallow-submodules --jobs 8 \
        https://github.com/espressif/esp-idf.git "$IDF_DIR.partial"
    mv "$IDF_DIR.partial" "$IDF_DIR"
else
    have="$(git -C "$IDF_DIR" describe --tags --exact-match 2>/dev/null || echo unknown)"
    [ "$have" = "$IDF_VERSION" ] || die "$IDF_DIR is at '$have', expected $IDF_VERSION. Move it aside or set ADSB_IDF_DIR."
    info "ESP-IDF $IDF_VERSION already cloned"
fi

info "installing compiler and Python environment for $IDF_CHIP"
( unset IDF_PATH IDF_PYTHON_ENV_PATH; cd "$IDF_DIR" && ./install.sh "$IDF_CHIP" )

if [ "$PLATFORM" = linux ] && [[ " $(id -nG) " != *" dialout "* ]]; then
    warn "you are not in the dialout group, so flashing may be refused."
    warn "run: sudo usermod -aG dialout \"\$USER\", then log out and back in."
fi

load_idf
info "ready: $(idf.py --version)"
info "next: scripts/build.sh"
