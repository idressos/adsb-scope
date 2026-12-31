# Reliability

The board is meant to be plugged in and left alone. This describes how it deals with failures, and how
to test that.

## Failure handling

| Failure | Response |
|---|---|
| Crash | restart; reason and place in `logs/log.txt`, full record in flash for `make crash` |
| Stuck task or interrupt | watchdogs restart the board after at most 20 s |
| Stuck scheduler | a separate hardware watchdog resets the chip after 30 s |
| Memory running out, or drawing too slowly for ten minutes | the health monitor logs it and restarts |
| Slow memory leak | the lowest free memory of each hour is compared; a steady fall over a day is logged |
| Server or network unavailable | retries at growing intervals up to 30 s; the network is joined afresh after ten minutes; never a restart |
| Display does not start | network and USB keep working; another attempt after ten minutes |
| Faulty update | signature check, a five-minute trial, and an automatic return to the previous version; given up after two attempts |
| Invalid or missing `config.json` | the last valid settings stay in force, from a copy in NVS |
| Power loss while saving settings | either the old or the new settings remain |
| Burn-in | the picture moves by two pixels every four minutes; the screen dims when idle |

The server answers malformed requests with an error, survives a full disk, and is restarted by systemd
if it fails.

## Testing it

With the board connected:

    scripts/configure.py fail crash
    scripts/configure.py fail hang
    scripts/configure.py fail leak

The board has to be back within half a minute, with the cause in `logs/log.txt`.

For the longest frame times, run the server with `--replay stress` and zoom in to 5 NM.

For an endurance test, let the board run and look at its reports:

    node scripts/soak-report.mjs --since 2026-01-31T12:00

It passes if there are no restarts other than power cuts, no allocations by the board's own tasks and
no steady fall in free memory.

## Measurements

On a V1 board:

| | |
|---|---|
| Drawing time with 40 aircraft within 5 NM, 99th percentile | 17 ms of the 33 ms available |
| Load on the drawing core with that traffic | 25 % |
| Load with ordinary traffic at 40 NM | below 1 % |
| Recovery from a crash | 3 s |
| Recovery from a frozen task | 23 s |
| Reconnecting after the server restarts | 8 s |
| Update over Wi-Fi | 25 to 30 s |
| Longest uninterrupted run measured | 4 days, without restarts, late frames or loss of memory |

Not tested: loss of power during an update, and V2 boards.
