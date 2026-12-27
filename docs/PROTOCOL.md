# Protocol

The single source of truth for the `/scope.bin` frame and the BLE GATT layout. Server,
bridge and firmware all follow this file. A change to the format bumps the version byte
and updates every side in the same commit.

**Current version: 1.** All integers are little-endian. Every field is naturally aligned.

## Scope frame

A 24-byte header, then `count` records of 44 bytes, sorted by distance ascending.
`count` is at most 40, so a frame is at most 24 + 40 × 44 = **1784 bytes**.

### Header

| Off | Type | Field | Notes |
|---|---|---|---|
| 0 | u32 | magic | ASCII `SCOP`: bytes 53 43 4F 50, or 0x504F4353 read as a u32 |
| 4 | u8 | version | 1 |
| 5 | u8 | flags | bit0 feed stale, bit1 emergency present, bit2 watchlist hit present |
| 6 | u16 | count | number of records, 0 to 40 |
| 8 | u32 | sequence | see [Sequence numbers](#sequence-numbers) |
| 12 | u32 | server time | unix seconds |
| 16 | u16 | feed age | ms since the source last delivered data. Saturates: 65535 means that or longer |
| 18 | u16 | total | aircraft with a position inside `radius_nm`, before the cap of 40 |
| 20 | i16 | UTC offset | minutes to add to server time for the configured timezone |
| 22 | u16 | reserved | zero |

The request takes no parameters. The nearest 40 inside a small radius are always the first
entries of the nearest 40 inside a large one, so one frame serves every zoom level and the
board zooms without asking the server. When total exceeds count the board shows "40 of 213",
so that an empty outer ring is not mistaken for an empty sky.

### Record

| Off | Type | Field | Unknown value |
|---|---|---|---|
| 0 | u32 | ICAO address in bits 0–23. Bit 24 set: not a real ICAO address (`~` prefix in the feed) | – |
| 4 | i16 | north offset from home, 10 m | – |
| 6 | i16 | east offset from home, 10 m | – |
| 8 | i16 | north velocity, dm/s | 0, so the target holds still |
| 10 | i16 | east velocity, dm/s | 0 |
| 12 | i16 | barometric altitude, 25 ft | -32768 |
| 14 | i16 | vertical rate, ft/min | -32768 |
| 16 | u16 | squawk as plain decimal, e.g. 7700 | 65535 (0 is the real code 0000) |
| 18 | u8 | heading, degrees / 2, 0 to 179 | 255 |
| 19 | u8 | flags, below | – |
| 20 | u8 | emitter category as written in hex: `A3` is 0xA3 | 0 |
| 21 | u8 | altitude colour index, 0 to 15 | 0 |
| 22 | char[8] | callsign, space padded | spaces |
| 30 | char[8] | registration, space padded | spaces |
| 38 | char[4] | ICAO type designator, space padded | spaces |
| 42 | u16 | position age when the frame was built, 100 ms. Saturates at 65535 | – |

Flags: bit0 on ground, bit1 watchlist, bit2 emergency, bit3 military, bit4 first sighting,
bit5 rapid descent, bit6 orbiting. Bit 7 is reserved, zero.

Colour index: 0 altitude unknown, 1 on ground, 2 to 15 ascending altitude bands. The server
config sets the band edges. The RGB value for each index is compiled into the firmware,
because the frame carries only the index.

Values outside a field's range are clamped, never wrapped. Text is printable ASCII; any
other byte becomes a space.

### Which aircraft are included

Aircraft with a position no older than 60 s inside `radius_nm`, and in the air unless the server
config sets `show_ground`. If more than 40 qualify, those
flagged emergency or watchlist are kept first and the nearest of the rest fill the remaining
places. Without this, a 7700 at 60 NM would vanish behind 40 nearer aircraft.

### Position age and motion

The server builds one frame each time it takes in source data. It advances every position by
its age, using its velocity, so all positions are for the moment the frame was built. The board
extrapolates from there. Skipping this step would make targets jump backwards at each update,
because receivers keep repeating an old position until a new one arrives.

The board's age for a target is the record's age plus the time since the frame was accepted.
It dims a target at 15 s and drops it at 60 s. It removes a target at once if a new frame
omits it.

### Validation

A receiver drops the whole frame unless the magic and version match, count ≤ 40, and the
length is exactly 24 + 44 × count.

### Sequence numbers

- The server increments the sequence each time it builds a frame: on new source data, and
  when the feed-stale flag changes.
- The server starts the sequence at the current unix time, so it does not go backwards when
  the server restarts.
- The same sequence as the last accepted frame is a duplicate.
- Compare with modular arithmetic: `(int32_t)(new - last) < 0` means out of order.
- After 10 s without an accepted frame, or on a new connection, accept any sequence. This is
  what stops a server whose clock was corrected backwards from locking the board out.

### ETag

`/scope.bin` returns a weak ETag computed over the frame **without bytes 8 to 17** (sequence,
server time, feed age). Those change every second, so an ETag over the full frame would never
match. A 304 means no new source data: the board keeps its targets, treats the link as alive,
and ages the feed itself.

## Aircraft detail

`/flight/:icao24` describes one aircraft; the address is six hex digits, with `~` in front if it
is not a real ICAO address. 404 means it is not in the feed. The board asks again every two
seconds while an aircraft is selected.

The body is one flat JSON object of at most 1024 bytes, so that the board can read it without a
parser: no nesting, and texts are printable ASCII without quotes or backslashes. A text that is
not known is `""`, a number `null`.

| Key | Type | |
|---|---|---|
| `icao24`, `callsign`, `registration` | text | |
| `type`, `type_name` | text | `A20N`, `AIRBUS A-320neo` |
| `operator` | text | airline, from the callsign prefix. Never a private owner's name |
| `route` | text | airport codes, `LHR-DXB`. The route on file for the flight number; may be wrong |
| `distance_nm` | number | one decimal |
| `bearing_deg`, `speed_kt`, `altitude_ft`, `vertical_rate_fpm` | number | |
| `squawk` | text | four digits |

## Airspace

`/airspace.json` names the airspace over home and its frequencies, from the server's config. The
board asks once a minute. Same form as `/flight`: one flat line, at most 1024 bytes.

| Key | Type | |
|---|---|---|
| `icao` | text | four letters |
| `label1`, `label2` | text | what the frequency is for |
| `freq1`, `freq2` | text | MHz with three decimals, `118.300` |

Every value is `""` until the config is filled in, and the board then shows a dash. Neither side
ever supplies a value of its own.

## Firmware

`/firmware.json` describes the published image as one flat line: `id` (the first 16 hex digits of
its ELF hash, `""` if there is none), `version` and `size`. `/firmware.bin?id=ID&offset=N` returns
the bytes from N, at most 1536 of them; 404 if the image is another one by now.

The board asks once an hour. It installs an image whose id is not its own, provided that it is
signed with the key of the running firmware, and goes back to the old one unless the new one draws
the screen and reaches the server within five minutes. An image that failed twice is left alone.

## Report

Once a minute the board sends `/report?boots=..&up_s=..&...`: counters and measurements about
itself, whole numbers only. The server appends them to `data/board.csv`; the columns are listed in
`server/src/board-log.js`. The answer is `{}`.

## BLE GATT

The board is the peripheral; the bridge is the central.

| | UUID | Properties |
|---|---|---|
| Service | `6d8a02e3-c32b-44eb-b05a-5a84a6a6f1b4` | |
| Scope | `6d8a0001-c32b-44eb-b05a-5a84a6a6f1b4` | write without response, central → board |
| Control | `6d8a0002-c32b-44eb-b05a-5a84a6a6f1b4` | write, central → board |
| Status | `6d8a0003-c32b-44eb-b05a-5a84a6a6f1b4` | notify, board → central |

### Scope: chunked messages

Each write is a 4-byte chunk header followed by payload, up to ATT MTU − 3 bytes in total.

| Off | Type | Field |
|---|---|---|
| 0 | u8 | message type: 1 scope frame, 2 flight detail, 3 airspace |
| 1 | u8 | message id, incremented per message, wraps |
| 2 | u8 | chunk index, from 0 |
| 3 | u8 | chunk count, 1 to 255 |

Type 1 is the `/scope.bin` body, unmodified. Types 2 and 3 are the `/flight/:icao24` and
`/airspace.json` bodies, at most 1024 bytes each. Chunks arrive in order. A chunk with a
different id, or an unexpected index, discards the partial message. At the minimum MTU of 23
a full frame takes 112 chunks.

### Control: central → board

| Bytes | Meaning |
|---|---|
| `01` u32 icao | select aircraft and show its detail; 0 clears |

### Status: board → central

Sent on change and every 10 s. The user selects on the board, so this is how the bridge learns
whose detail to send.

| Off | Type | Field |
|---|---|---|
| 0 | u8 | status version, 1 |
| 1 | u8 | health flags: bit0 rebooted by the health monitor, bit1 config error |
| 2 | u16 | reserved, zero |
| 4 | u32 | selected ICAO address, 0 for none |
| 8 | u32 | last accepted sequence |
| 12 | u32 | uptime, seconds |

Sixteen bytes, so it fits one notification at the minimum MTU.
