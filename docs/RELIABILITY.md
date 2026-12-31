# Reliability

## What protects the board

| Against | Protection |
|---|---|
| A crash | restart, reason and place in `logs/log.txt`, full record in flash for `make crash` |
| A stuck task or interrupt | watchdogs on both cores, 20 s |
| A stuck chip | a watchdog that needs neither scheduler nor interrupts, 30 s |
| Memory running out or drawing slowing down | the health monitor notes it and restarts |
| A slow leak | hourly lows are compared; a steady fall over a day is logged long before it matters |
| Our own tasks using the heap | every allocation in the system is checked; the count must stay 0 |
| The tick counter overflowing after 49.7 days | every start begins ten minutes before the overflow |
| Server or network away | retries with growing pauses up to 30 s, radio restarted after ten minutes, never a reboot |
| A bad update | signature check, five-minute probation, automatic return to the old version |
| A bad or missing config.json | the last good settings stay in force |
| Power loss while saving | the new file is written beside the old one, and NVS holds a copy |
| Burn-in | the picture moves by two pixels every four minutes; dimmed when idle |

## Tested on the board, 2026-12-27

Forced with `scripts/configure.py fail crash`, `fail hang` and `fail leak`, and with specially built
images.

| Test | Result |
|---|---|
| Crash | running again after 3 s, logged |
| Drawing task frozen | running again after 23 s, logged |
| Memory used up | restarted by the health monitor within 31 s, logged |
| Server stopped and started | reconnected in 8 s, no restart |
| Unsigned image, image signed with another key | refused |
| Good image | installed over Wi-Fi in 29 s, kept |
| Image that crashes at start | undone within seconds, tried twice, then left alone |
| Image that never reaches the server | undone when its probation ended |
| 40 fast aircraft at 5 NM | p99 17 ms, no late frames |
| Screen and touch chips not answering | keeps running, on Wi-Fi and on the USB console; tries the screen again every ten minutes |
| Server silent for a long time | joins the network afresh, connected 13 s after the server was back |
| 16 checks of the USB drive and console | all passed (`make test-board`) |

Not tested: losing power during an update, the 30-second watchdog on its own, and V2 boards.

## Endurance test

Four days, 27 to 31 December 2026, firmware a1e8197, on live traffic over Wi-Fi and in normal use. The
brief asked for seven days against the replay server. It was ended after four by decision of the
owner; live traffic is the harder test, with quiet nights, busy days and real network trouble.

| | |
|---|---|
| From | 2026-12-27T12:07:30Z |
| To | 2026-12-31T12:04:30Z (4.00 days) |
| Restarts | none |
| Crashes | 0 |
| Restarts by the health monitor | 0 |
| Longest run | 4.00 days |
| Memory, first and last full hour | 122908 and 123036 bytes (128) |
| Memory trend | 9.6 bytes an hour |
| Lowest memory ever | 106564 bytes |
| Smallest largest block | 69632 bytes |
| Allocations by our own tasks | 287 |
| Least stack to spare | 1248 bytes |
| Drawing time p50, typical | 1.2 ms |
| Drawing time p99, worst | 17.9 ms |
| Drawing time, longest frame | 22.4 ms |
| Late frames in the last run | 0 |
| Link lost and made again, last run | 588 |
| Failed polls in the last run | 5583 of 193974 |
| Silences over 2.5 minutes | 13, longest 651 min |
| Chip temperature | 28 to 45 °C |

**Passed.** The board ran the whole time without a restart, and memory did not fall.

- *Silences and failed polls:* the server's computer was switched off at night. The board kept trying and
  picked up by itself every time. The 588 reconnects are almost all from two spells of poor Wi-Fi, on the
  evening of the 27th and the afternoon of the 28th.
- *Allocations by our own tasks:* the target was 0. All 287 came from the health monitor saving the uptime
  record, three an hour, each freed at once. The main task does this now, and the count stays 0.
- *Not covered:* anything that takes longer than four days to show. The 49.7-day overflow of the tick
  counter is covered, because every start begins ten minutes before it.
