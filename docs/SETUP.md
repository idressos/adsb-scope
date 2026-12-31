# Setup

1. [Server](#1-server)
2. [Board](#2-board)
3. [Your own receiver](#3-your-own-receiver) (optional)
4. [Updating](#4-updating)
5. [Troubleshooting](#5-troubleshooting)

All commands are run from the root of the repository.

## 1. Server

    make aircraft-db
    cp server/config/config.example.yaml server/config/config.yaml

Edit `server/config/config.yaml`:

| Setting | Meaning |
|---|---|
| `home` | your position; the scope is centred on it |
| `timezone` | for the clock on the board, such as `Europe/Athens` |
| `radius_nm` | how far to look, at most 160 |
| `listen.host` | this computer's own address on the local network |
| `sources` | where aircraft come from, see [below](#sources) |
| `watchlists` | registrations, types, airlines or owners, and address ranges to be alerted about |
| `airspaces` | names and frequencies shown at the top of the scope |

Changes apply as soon as the file is saved, except for `listen`.

Run it in the foreground with `make server`, or in the background with:

    make install-server

This installs the systemd user service `adsb-shaper`, which starts with the computer and restarts
itself if it fails.

    systemctl --user status adsb-shaper
    journalctl --user -u adsb-shaper -f
    systemctl --user disable --now adsb-shaper      # remove it again

If a firewall is active, allow the local network to reach the server. With `ufw`, using your own
interface and network:

    sudo ufw allow in on eth0 from 192.168.1.0/24 to any port 8080 proto tcp

The server has no authentication, and the positions it serves reveal where home is. Keep it on the
local network.

### Sources

`sources.use` selects how aircraft are collected:

| `use` | Aircraft come from |
|---|---|
| `online` | the online services only |
| `receiver` | your own receiver only |
| `combined` | your receiver for what it hears, the online services for everything else |
| `failover` | your receiver, and the online services only while it is down |

Online services are tried in the order listed. If one fails or reaches its limit, the next takes
over. They are polled only while a board is asking, and receive your position rounded to 0.1 degree.

| `provider` | Key | Allowance |
|---|---|---|
| `adsb_fi` | none | 1 request a second |
| `adsb_lol` | optional | 500 requests a day without a key, more with one |
| `flyitaly` | required | 300,000 requests a month on the free plan |
| `airplanes_live` | required, paid | depends on the plan |

### Airspaces

The names and frequencies on the scope come only from this list. It is empty by default, and the
board then shows a dash. `config.example.yaml` describes the format. Where entries overlap, the one
with the highest priority is shown, with its first two frequencies. A label of up to three letters
fits beside the first frequency.

## 2. Board

### Flash the firmware

On Ubuntu or macOS:

    make setup      # installs ESP-IDF into ~/esp, and system packages with sudo where needed
    make flash      # PORT=/dev/... selects a port

`scripts/setup.sh --no-packages` leaves out the system packages and the udev rule.

The first build creates `firmware/signing_key.pem`. **Keep a private copy of it.** Boards accept
updates over Wi-Fi only if they are signed with the same key.

### Configure it

Connected to a computer, the board appears as a drive named `ADSB-SCOPE`. Edit `config.json` in a
text editor, then eject the drive. The new settings apply at once. If the file has a mistake, the
board keeps its previous settings, shows the reason on screen and in `logs/log.txt`, and offers the
drive again. If the file is deleted, the board writes a new one with the current settings.

The same can be done from a terminal:

    scripts/configure.py set wifi.ssid=NAME wifi.password=- server.host=192.168.1.10
    scripts/configure.py get

A value of `-` is asked for, which keeps passwords out of the shell history. `server.host` is the
address from `listen.host`.

| Setting | Meaning |
|---|---|
| `wifi.ssid`, `wifi.password`, `wifi.hostname` | the network to join; 2.4 GHz only |
| `server.host`, `server.port`, `server.poll_ms` | where the server is and how often to ask |
| `display.brightness` | 0 to 255 |
| `display.idle_dim_s` | seconds until the screen dims, 0 for never |
| `display.default_range_nm` | zoom at start, 5 to 160 |
| `display.auto_rotate` | whether the picture turns with the board |
| `alerts.squawk`, `.watchlist`, `.rapid_descent`, `.orbiting` | which alerts are on |
| `alerts.volume` | 0 to 100, 0 for silent. `scripts/configure.py beep alarm` plays the alarm |

The Wi-Fi password is stored unencrypted. Anyone who holds the board can read it.

## 3. Your own receiver

With an RTL-SDR stick in the computer that runs the server, on Ubuntu or Debian:

    scripts/setup-receiver.sh

This installs and starts `readsb`, listens for half a minute and reports what it heard. Then set in
`server/config/config.yaml`:

    sources:
      use: combined
      local:
        url: "file:///run/readsb/aircraft.json"

For a receiver on another machine, give the address of its `aircraft.json` instead. `readsb` and
`dump1090-fa` are supported.

For 1090 MHz each rod of a dipole should be 6.9 cm long, and the antenna should stand upright with
as clear a view of the sky as possible. This shows live what it receives, for finding a good place:

    scripts/receiver-watch.mjs

Only one program can use the stick at a time. To free it for another and to take it back:

    scripts/setup-receiver.sh pause
    scripts/setup-receiver.sh resume

## 4. Updating

    make publish                    # build, and offer the result through the server
    scripts/configure.py update     # let a connected board look now

Boards look for new firmware once an hour. If a new version does not draw the screen and reach the
server within five minutes, the board returns to the previous one. Without the signing key, update
by cable with `make flash`.

After changing the server, run `systemctl --user restart adsb-shaper`.

## 5. Troubleshooting

| Problem | What to do |
|---|---|
| "server not answering" on the board | check `listen.host`, `server.host` and the firewall |
| "Wi-Fi network not found" | the network has to offer 2.4 GHz |
| No aircraft | `curl http://ADDRESS:8080/health` shows the state of every source and the last error |
| The board is not found over USB | unplug it, hold BOOT, plug it in, release BOOT, then `make flash` |
| Permission denied on the port (Linux) | `sudo usermod -aG dialout "$USER"`, then log in again |
| The board restarted by itself | the reason is in `logs/log.txt` on its drive |
| A crash | `make crash` shows it with source lines |

More about a connected board:

    scripts/configure.py status                 # version, settings, memory
    scripts/configure.py stats                  # connection, drawing times, counters
    scripts/configure.py logs                   # live log
    scripts/configure.py screenshot out.png
    scripts/configure.py console                # all commands, see "help"

The board reports its health to the server once a minute. `make soak-report` sums that up.
