# adsb-scope

A desk radar scope that shows the aircraft around you, live, on a 1.8 inch AMOLED display.

<p align="center">
  <img src="docs/images/scope.png" width="260" alt="Radar scope with 39 aircraft within 160 NM and the details of the selected flight">
  <img src="docs/images/alert.png" width="260" alt="Emergency alert for squawk 7700 with a red frame">
  <img src="docs/images/list.png" width="260" alt="List of aircraft with type, altitude and distance">
</p>
<p align="center">
  <img src="docs/images/sideways.png" width="420" alt="The scope with the board turned sideways">
</p>

Screenshots taken from the board: the scope, an emergency alert (with made-up traffic), the list view,
and the layout with the board turned sideways.

It has two parts:

- **The server** (`server/`, Node.js) collects aircraft positions from your own ADS-B receiver, from
  an online service, or from both. It filters, enriches and projects them, and offers the result
  as a compact binary frame.
- **The firmware** (`firmware/`, ESP-IDF) runs on a Waveshare ESP32-S3-Touch-AMOLED-1.8. It fetches
  the frame over Wi-Fi once a second and draws it at up to 30 frames a second.

## Features

- Smooth zoom from 5 to 160 NM, touch selection, a list view, and a picture that turns with the board
- Flight, airline, route, type, altitude, climb, speed, distance and bearing for the selected aircraft
- Visual and audible alerts for emergency squawks, watchlists, rapid descents and circling
- Works with an RTL-SDR receiver, free online sources, or a combination
- Built to run unattended: watchdogs, crash records, signed updates over Wi-Fi with rollback

## Requirements

- Waveshare ESP32-S3-Touch-AMOLED-1.8, V1 or V2. The firmware detects which one it runs on.
- A computer on the same network for the server: Linux or macOS with Node.js 22 or newer
- 2.4 GHz Wi-Fi
- Optional: an RTL-SDR stick with a 1090 MHz antenna

## Quick start

See it work with made-up traffic, without any hardware:

    make demo
    curl http://127.0.0.1:8080/scope.json

For the real thing, [docs/SETUP.md](docs/SETUP.md) goes through it step by step. In short:

    make aircraft-db        # download the aircraft and airline databases
    make install-server     # run the server in the background (Linux)
    make setup              # install the firmware toolchain
    make flash              # build the firmware and flash the board
    scripts/configure.py set wifi.ssid=NAME wifi.password=- server.host=ADDRESS

## Using the scope

| Do this | To |
|---|---|
| Tap an aircraft | select it and show its details |
| Tap empty space | clear the selection |
| Drag up or down | step through the aircraft in order of distance |
| Slide left or right | zoom out or in |
| Turn the board on its side | rotate the picture |
| Press BOOT | switch between scope and list; tap a row to go to that aircraft |
| Hold BOOT | show diagnostics |
| Lay it face down | switch the screen off and stop polling until it is turned over |

The colour of an aircraft is its altitude, from orange (low) to purple (high). The line ahead of it
ends where it will be in a minute, and is cut short if that is far away. The details read: flight,
registration, type; airline, route, squawk; altitude, climb or descent in feet per minute, ground
speed, distance and bearing. After `idle_dim_s` without a touch or movement the screen dims, and the
next touch only wakes it.

## Alerts

| Alert | Shown as | Default |
|---|---|---|
| Squawk 7500, 7600 or 7700 | red pulsing frame, flashing ring, alarm | on |
| Aircraft on the watchlist | amber frame, chime | on, with an empty list |
| Rapid descent: at least 5,000 ft/min for 5 s | amber frame, chime | off |
| Circling: two full turns within 20 minutes | amber frame, chime | off |

Tap the screen or press BOOT to dismiss an alert. The same aircraft does not raise it again until it
has been over for ten minutes. An emergency stays on screen until dismissed, and its alarm sounds
every ten seconds, at most six times. An emergency code counts once it has been received twice over
at least 4 seconds. No alerts are raised from data older than 15 seconds.

## Documentation

- [docs/SETUP.md](docs/SETUP.md): installation, configuration, receiver, updates, troubleshooting
- [docs/PROTOCOL.md](docs/PROTOCOL.md): everything the server and the board exchange
- [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md): architecture, tests and conventions
- [docs/RELIABILITY.md](docs/RELIABILITY.md): failure handling, and how to test it

## Data sources

The online sources have terms of their own:

- [adsb.fi](https://adsb.fi): personal, non-commercial use, at most one request a second
- [adsb.lol](https://www.adsb.lol): [ODbL 1.0](https://opendatacommons.org/licenses/odbl/summary/),
  with a daily quota. Routes come from here too.
- Aircraft and airline data: [tar1090-db](https://github.com/wiedehopf/tar1090-db), based on the
  [Mictronics database](https://www.mictronics.de/aircraft-database/)

This is a hobby display. Do not use it for navigation or for anything that safety depends on.

## License

Licensed under the [Apache License, Version 2.0](LICENSE). You may use, share and change this
software freely, including commercially. If you pass on a changed version, keep the copyright and
the attributions in [NOTICE](NOTICE), and state in the files you changed that you changed them.

Copyright 2026 Ioannis Dressos
