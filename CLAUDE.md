# CLAUDE.md

Guidance for working in this repository.

## What it is

A desk radar scope: `server/` (Node.js, ES modules) collects ADS-B data and serves a compact binary
frame; `firmware/` (ESP-IDF 6.1.1, C) shows it on a Waveshare ESP32-S3-Touch-AMOLED-1.8. Read
`docs/DEVELOPMENT.md` for the architecture and `docs/PROTOCOL.md` before touching the wire format.

## Commands

    make test                       # all host tests; run before every commit
    make lint                       # shellcheck
    make build                      # firmware
    make flash                      # build and flash a connected board
    make publish                    # build and offer the firmware to boards over Wi-Fi
    make demo                       # server with invented traffic
    systemctl --user restart adsb-shaper        # after server changes, if installed as a service
    scripts/configure.py stats      # state of a connected board; also status, logs, screenshot, input

## Rules

- The server computes, the board displays. Do not move calculations to the firmware.
- `docs/PROTOCOL.md` is the contract. Change it together with `server/src/protocol.js`,
  `firmware/components/scope_proto` and the version byte.
- The board must run for years unattended. No heap allocation in the `render`, `input` and `health`
  tasks, no blocking call without a timeout, no 32-bit millisecond arithmetic, no reboot because
  a server or network is away.
- Put logic that does not need the hardware into `firmware/components/scope_core` or `config`, and
  test it in `firmware/test_host`.
- Never invent or correct an ATC frequency or airspace. They come from the user's configuration only,
  and are shown completely or as a dash.
- Requests to online sources go through the token bucket in `http-source.js`, without exception.
- `config_t`, `config.default.json` and `config.schema.json` in `firmware` describe the same settings.
  Tests compare them.
- Do not commit `server/config/config.yaml`, `server/data` or `firmware/signing_key.pem`.
- New source files start with the two SPDX lines used in the others.

## Style

- Comments explain why, not what. Plain ASCII punctuation in code and documentation.
- Documentation describes the present state, not how it came about.
- Commit messages are a single short line in the imperative. One logical change per commit.
