# adsb-scope

A desk radar scope. `server/` turns an ADS-B feed into a compact frame; `firmware/` draws it on
a Waveshare ESP32-S3-Touch-AMOLED-1.8 (V1 or V2, detected at boot).

Status: Phase 3. The server works. The board can be set up over USB and shows its settings, but
does not connect to the server yet.

## Run the server

    make demo           # made-up traffic, no setup needed
    make aircraft-db    # once: registrations, types, owners

For real traffic, copy `server/config/config.example.yaml` to `config.yaml` beside it, set `home`
to your coordinates, then `make server`. Changes to the file apply at once, except `listen`.

    curl http://127.0.0.1:8080/scope.json    # what the board will receive, readable
    curl http://127.0.0.1:8080/health        # active source and errors

Record and replay: `node src/main.js --record day.jsonl`, then `--replay day.jsonl`.

## Build and flash (Ubuntu or macOS)

    make setup      # installs ESP-IDF 6.1.1 into ~/esp; asks for sudo on Linux if packages are missing
    make flash      # builds, finds the board, flashes. PORT=/dev/... to choose one
    make monitor    # Ctrl-] to leave

`scripts/setup.sh --no-packages` skips apt, brew and the udev rule.

**Board not responding over USB:** unplug it, hold BOOT, plug it back in, release BOOT, then
`make flash` again.

**Permission denied on Linux:** `sudo usermod -aG dialout "$USER"`, then log out and back in.

## Set up the board

Plugged into a computer, the board appears as a small drive called `ADSB-SCOPE`. Edit
`config.json` in any text editor, then **eject** the drive: the board applies the file at once.
If something is wrong with it, the board keeps its previous settings, says what the problem is
on screen and in `logs/log.txt`, and shows the drive again so you can fix it. Deleting the file
gets you a fresh one with the current settings.

Or from a terminal:

    scripts/configure.py set wifi.ssid=Home wifi.password=- server.host=192.168.1.10
    scripts/configure.py get
    scripts/configure.py status

`-` asks for the value, which keeps a password out of the shell history. Saving this way takes a
few seconds, because the drive has to disappear and come back for the computer to notice the new
file. Passwords are stored unencrypted on the board: anyone holding it can read them.

## Test

    make test
    make lint       # needs shellcheck
    make test-board # tries out the USB drive and console of a connected board (Linux desktop)

## Data sources

Your own `readsb` or `dump1090-fa` receiver, or an online source. The default is
[adsb.fi](https://adsb.fi), free for personal, non-commercial use, with
[adsb.lol](https://www.adsb.lol) ([ODbL 1.0](https://opendatacommons.org/licenses/odbl/summary/))
as backup. Their free allowances suit one device, not a fleet. `docs/DESIGN_REVIEW.md` compares
the alternatives, including paid ones.

## Documents

- `docs/PROTOCOL.md`: wire format and BLE layout, the single source of truth
- `docs/DESIGN_REVIEW.md`: where and why this differs from the original brief
- `docs/RELIABILITY.md`: soak-test results, once there are any
