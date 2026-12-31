# adsb-scope

A desk radar scope. `server/` turns an ADS-B feed into a compact frame; `firmware/` draws it on
a Waveshare ESP32-S3-Touch-AMOLED-1.8 (V1 or V2, detected at boot).

Status: complete, with a week-long endurance test in progress (`docs/RELIABILITY.md`).

## Using it

| Do this | To |
|---|---|
| Tap an aircraft | select it and see its details |
| Tap empty space | clear the selection |
| Drag up or down | step through the aircraft in order of distance |
| Slide left or right | zoom out or in, smoothly, from 5 to 160 NM |
| Turn the board on its side | the picture follows, with its own layout. `auto_rotate` turns this off |
| Press BOOT | switch between scope and list; tap a row to go to that aircraft |
| Hold BOOT | diagnostics |
| Lay it face down | screen off, and no more requests until it is turned over |

Colour is altitude, from orange (low) to purple (high). The thin line shows where an aircraft will
be in a minute. The bottom lines read: flight, registration, type; airline, route, squawk;
altitude, climb or descent in feet a minute, ground speed, distance and bearing. After
`idle_dim_s` without a touch or movement the screen dims; the next touch only wakes it.

## Alerts

| Alert | Looks like | On by default |
|---|---|---|
| Squawk 7500, 7600, 7700 | red pulsing frame, flashing ring, alarm | yes |
| On your watchlist | amber frame, chime | yes, but the list starts empty |
| Rapid descent: 5,000 ft/min or more for 5 s | amber frame, chime | no |
| Circling: two full turns within 20 minutes | amber frame, chime | no |

Tap the screen or press BOOT to dismiss one. It is not raised again for the same aircraft until it
has been over for ten minutes. An emergency stays on screen until dismissed, and its alarm repeats
every ten seconds, six times at most. There are no alerts while the data is more than 15 seconds
old. An emergency code must be received twice over at least 4 seconds before it counts.

    scripts/configure.py set alerts.volume=60     # 0 to 100, 0 is silent
    scripts/configure.py beep alarm               # hear it
    scripts/configure.py set alerts.orbiting=true

Watchlists are in the server's `config.yaml`: registrations, types, airlines or address ranges.

## Airspace

The names and frequencies shown at the top come only from `airspaces` in the server's
`config.yaml`, which is empty until you fill it in from your own reference material. Until then the
board shows a dash. The first two frequencies of an entry are shown; labels of up to three letters
fit beside the first.

## Run the server

    make demo           # made-up traffic, no setup needed
    make aircraft-db    # once: registrations, types, owners

For real traffic, copy `server/config/config.example.yaml` to `config.yaml` beside it, set `home`
to your coordinates, then `make server`. Changes to the file apply at once, except `listen`.

`make install-server` runs it in the background instead, starting with the computer (Linux). Its log:
`journalctl --user -u adsb-shaper -f`. To stop it for good:
`systemctl --user disable --now adsb-shaper`.

    curl http://127.0.0.1:8080/scope.json    # what the board will receive, readable
    curl http://127.0.0.1:8080/health        # active source and errors

`--replay stress` puts 40 fast aircraft within 5 NM, the hardest case for the display.

Record and replay: `node src/main.js --record day.jsonl`, then `--replay day.jsonl`.

## Build and flash (Ubuntu or macOS)

    make setup      # installs ESP-IDF 6.1.1 into ~/esp; asks for sudo on Linux if packages are missing
    make flash      # builds, finds the board, flashes. PORT=/dev/... to choose one
    make monitor    # Ctrl-] to leave

`scripts/setup.sh --no-packages` skips apt, brew and the udev rule.

**Board not responding over USB:** unplug it, hold BOOT, plug it back in, release BOOT, then
`make flash` again.

**Permission denied on Linux:** `sudo usermod -aG dialout "$USER"`, then log out and back in.

## Update the board

    make publish                    # build, and offer the result through the server
    scripts/configure.py update     # have the board look now instead of within the hour

The board installs it over Wi-Fi and goes back to the old version by itself if the new one does not
draw the screen and reach the server within five minutes. It only accepts firmware signed with
`firmware/signing_key.pem`, which the first build creates and git ignores. **Keep a private copy.**
Without the key a board can still be updated, but only by cable: `make flash`.

## When something goes wrong

The board restarts itself after a crash, a freeze, or if memory runs out, and writes the reason to
`logs/log.txt` on its drive. Hold BOOT for the counters. `make crash` explains the last crash with
source lines. Once a minute the board reports its health to the server, which keeps it in
`server/data/board.csv`; `make soak-report` sums it up.

## Use your own receiver

With an RTL-SDR stick plugged into the computer that runs the server (Ubuntu or Debian):

    scripts/setup-receiver.sh

It installs `readsb`, starts it, listens for half a minute and says what it heard. Then choose in
`server/config/config.yaml`, under `sources`, how to use it. Changes apply at once.

| `use:` | Aircraft come from |
|---|---|
| `combined` | your receiver for what it hears, the online source for everything else |
| `receiver` | only your receiver |
| `online` | only the online source |
| `failover` | your receiver, and the online source only while that is down |

`combined` suits an antenna that does not see the whole sky. `curl http://<server>:8080/health` shows
under `seen_by` how many aircraft each of the two knows, and how many only it knows.

To find the best place for the antenna, watch this while you move it:

    scripts/receiver-watch.mjs

To use the stick for something else, such as listening to the radio with SDR++ or GQRX:

    scripts/setup-receiver.sh pause
    scripts/setup-receiver.sh resume

## Connect the two

The board must reach the server over the local network, on 2.4 GHz Wi-Fi. Set `listen.host` in
`server/config/config.yaml` to the computer's own network address, give the board the same address
(next section), and open the port if a firewall is running. On Ubuntu, with your own interface name
and network:

    sudo ufw allow in on enp3s0 from 192.168.1.0/24 to any port 8080 proto tcp

To see what the board is doing:

    scripts/configure.py stats               # link state, drawing times, counters
    scripts/configure.py range 20            # zoom, until the next restart
    scripts/configure.py screenshot out.png
    scripts/configure.py input tap 100 200   # act as if touched; see help in the console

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

- `docs/PROTOCOL.md`: what the server and the board exchange, the single source of truth
- `docs/DESIGN_REVIEW.md`: where and why this differs from the original brief
- `docs/RELIABILITY.md`: soak-test results, once there are any
