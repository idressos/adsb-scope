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

**Running since 2026-12-27T12:07 UTC**, firmware a1e8197, on live traffic over Wi-Fi and in normal use. The
brief asked for the replay server; live traffic is the harder test, with quiet nights, busy days and
real network trouble. After seven days, `make soak-report` with this start goes here:

    node scripts/soak-report.mjs --since 2026-12-27T12:07

To pass: no restarts except for power cuts, no allocations by our own tasks, and no steady fall in
memory. Times when the server's computer was off show as silences and do not count against it.
