# Development

## Principles

- **The server computes, the board displays.** Positions reach the board as metres north and east of
  home, and velocities in the same frame. The board only extrapolates and scales.
- **The board runs unattended.** Nothing may leak, block for long or depend on a person. See
  [RELIABILITY.md](RELIABILITY.md).
- **[PROTOCOL.md](PROTOCOL.md) is the contract.** Change it, the server and the firmware together.

## Layout

| Path | Contents |
|---|---|
| `server/src` | the server |
| `server/config` | configuration schema and example |
| `firmware/main` | tasks: rendering, network, input, settings, console, health, updates |
| `firmware/components/scope_core` | platform-independent logic: motion, layout, gestures, alerts, HTTP client |
| `firmware/components/config` | settings: defaults, validation, `config.json` |
| `firmware/components/board` | panel, touch, motion sensor and button |
| `firmware/components/ui`, `sound` | canvas and fonts; alarm tones |
| `firmware/components/scope_proto` | the wire format as C structs, checked at compile time |
| `scripts` | build, flash, configure, deploy |

## Server

    receiver file or HTTP --+
                            +--> SourceManager --> Combiner --> ScopeBuilder --> ScopeState --> HTTP
    online services --------+

- `http-source.js` fetches one source. Requests to an online service pass a token bucket shared by
  the whole process, so neither retries nor a reloaded configuration can exceed its rate.
- `normalize.js` turns `readsb`, `dump1090-fa` and online responses into one record format.
- `source-manager.js` selects a source from a list, with failover, cooling-off and recovery.
- `combiner.js` merges the receiver with an online source. The fresher report of an aircraft wins, and
  the other fills in what it lacks.
- `scope-builder.js` filters, enriches, projects and flags aircraft. `behaviour.js` detects rapid
  descents and circling.
- `scope-state.js` holds the current frame, and `protocol.js` encodes it.

To add an online service that uses the `readsb` format, add an entry to `providers.js` and its name to
`config.schema.json`.

Run it with invented traffic, or record and replay real traffic:

    cd server
    node src/main.js --config config/config.example.yaml --replay synthetic
    node src/main.js --config config/config.example.yaml --replay stress      # 40 fast aircraft within 5 NM
    node src/main.js --record day.jsonl
    node src/main.js --replay day.jsonl

## Firmware

Built with ESP-IDF 6.1.1. `make setup` installs it, and `firmware/dependencies.lock` pins the
components.

| Task | Core | Work |
|---|---|---|
| `render` | 1 | draws the screen; the only task that uses the panel |
| `link` | 0 | Wi-Fi, polling, details, reports, updates |
| `input` | 0 | touch, button, motion sensor |
| `health` | 0 | watchdog, memory and speed checks |
| `sound` | 0 | tones |
| main | 0 | USB drive, console, settings, log file |

- **Drawing:** the screen is divided into tiles of 16 x 16 pixels. Each frame marks the tiles that
  changed, composes them from the background and every aircraft that touches them, and sends them to
  the panel. If nothing changed, nothing is drawn. In the rotated positions each strip is turned in
  memory first, because the panel cannot swap its axes.
- **Hand-over:** the network task fills one of three frame buffers and swaps pointers with the
  renderer. Neither waits for the other.
- **Memory:** buffers and task stacks are static or allocated at start. The `render`, `input` and
  `health` tasks must not allocate afterwards. The board counts violations as `own_allocations` in
  `scripts/configure.py stats`.
- **USB drive:** the FAT partition belongs either to the firmware or to the computer, never to both.
  Use `drive_lock` and `drive_unlock` around file access.
- **Time:** use `esp_timer_get_time()`, which is 64 bits wide. The 32-bit tick counter starts ten
  minutes before its overflow, so that errors in handling it show up early.
- **Board revisions:** V1 has an SH8601 panel and FT3168 touch, V2 a CO5300 panel and CST820 touch.
  The address at which the touch chip answers tells them apart.

`scripts/make-fonts.py` and `scripts/make-icons.py` generate the fonts and symbols. Their output is
committed.

## Tests

    make test           # server, and the platform-independent firmware code compiled for this computer
    make test-board     # USB drive and console of a connected board (Linux desktop)
    make lint           # shell scripts, needs shellcheck

`make test` needs the firmware to have been built once, because it uses a component that the build
downloads. The host tests compile the firmware sources with the address and undefined behaviour
sanitizers. They run the HTTP client against the real server code, and check the settings code
against `config.schema.json`.

To test the display without touching it:

    scripts/configure.py input tap 100 200      # also: slide, up, down, button, long, turn 0-3
    scripts/configure.py screenshot out.png
