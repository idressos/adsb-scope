# Review of the project brief, 2026-12-26

Each item: what the brief says, why it is a problem, what replaces it.
All proposals were adopted on 2026-12-26. **Done** means already in the code or the protocol;
the rest land in the phase they belong to. Where this and the brief disagree, this wins.

## A. Will not work as written

**A1. The online sources have changed.** airplanes.live is now paid, from $25 a month. Compared on
2026-12-26:

| Source | Cost | Allowance | Verdict |
|---|---|---|---|
| adsb.fi | free, no key | 1 request/s, 250 NM, personal use | **default** |
| adsb.lol | free, no key | 500 a day; 1,000 with a key; 7,200 for feeders; EUR 20 to 999 for more | **free backup** |
| FlyItalyADSB | free key, or EUR 9 a month | 300,000 or 1,000,000 a month | **paid pick on price** |
| airplanes.live | $25 a month | 250,000 a month | **paid alternative** |
| OpenSky | free account | about 2,000 area queries a day, positions 5 s apart | too few |
| ADS-B Exchange | $10 | 10,000 requests | too few |
| FlightAware | per query | no area query listed | wrong shape |
| Flightradar24 | not established | their pricing page could not be read | not judged |

A live test at 160 NM over London, Rome, Athens and New York found adsb.fi and adsb.lol nearly
identical: 156/155, 63/65, 29/22 and 500/508 aircraft, median position age 0.3 s. The two keyed
sources are written to their published formats but untested, for want of a key.
**Done:** sources are an ordered list with automatic failover. Online sources are polled only
while a board is asking, through one rate limiter per provider for the life of the process,
and receive the home position rounded to 0.1 degree.

**A2. (Protocol done.) Dead reckoning would stutter backwards every second.** `readsb` keeps reporting an
aircraft's last position for up to 60 s and gives its age in `seen_pos`. The frame has no
position age, so the board extrapolates forward and then snaps back to the same old position.
*Change:* the server advances each position by its age before projecting.

**A3. (Protocol done.) Coasting would never trigger.** For the same reason: a lost aircraft stays in every
1 Hz frame, so "15 s without an update" is never seen on the board. The opposite also happens:
an aircraft pushed out of the nearest 40 would linger for 60 s as a ghost.
*Change:* use the spare u16 in the record for position age. Dim from 15 s. Remove a target
as soon as a fresh frame omits it. The board's own 15/60 s timers apply only if the link dies.

**A4. (Done.) Zero heap use after boot is not achievable for the whole device.** lwIP, the Wi-Fi
driver and `esp_http_client` allocate per packet or per request by design.
*Change:* zero allocations from our own tasks, enforced by a heap hook that fails the test
build. For the system as a whole, the hourly minimum of free heap must be flat.

**A5. (Done.) The USB drive takes over the port used for flashing.** The chip has one internal USB
PHY, shared by the flashing/debug port and the drive + console device. Once Phase 3 lands,
the automatic reset into the bootloader stops working.
*Change:* a `bootloader` console command that `flash.sh` sends first; holding BOOT stays as
the fallback.

**A6. The board comes in two revisions.** Units shipped since about 30 May 2026 are V2:
CO5300 panel and CST820 touch, not SH8601 and FT3168. **Done:** detected at boot, one binary.

**A7. The ETag would never match**, because sequence, time and feed age change every second.
**Done in PROTOCOL.md:** it is computed without those bytes.

**A8. A server restart could lock the board out.** "Discard out-of-order frames" plus a
sequence restarting at zero means every new frame is dropped. **Done in PROTOCOL.md:** the
sequence starts from unix time, and the board resynchronises after 10 s.

**A9. (Done.) Route had no data source.** ADS-B does not carry it and the aircraft database does not
hold it. *Change:* look it up by callsign in adsb.lol's static route files
(`vrs-standing-data.adsb.lol/routes/UA/UAE4.json`), on selection only, cached on the server.
Of two callsigns tried, one resolved and one returned 404, so the board shows a dash when there
is no answer. These are routes on file for a callsign, not a live flight plan, and can be wrong.
Their `/api/0/routeset` lookup returned an empty 201 on 2026-12-26, so it is not used.

**A10. The palette colours never reach the board**, only an index. **Done:** the server config
sets altitude bands, the firmware holds the colours.

## B. Works, but there is a better design

**B1. (Protocol done.) Remove the `range` parameter.** The nearest 40 within 20 NM are always the first
entries of the nearest 40 within 160 NM. So one frame serves every zoom level, zooming never
waits for data, and the server builds one frame per tick instead of one per range.

**B2. (Protocol done.) Say when the list is cut short.** In busy airspace the nearest 40 may all be within
30 NM, so 160 NM would show an empty outer ring that looks like empty sky. *Change:* put the
total count in the header's spare bytes and show "40 of 213". Emergency and watchlist aircraft
are always kept (**done in PROTOCOL.md**).

**B3. Drop LVGL. (Done.)** The scope needs its own renderer anyway. What is left is five text layouts.
LVGL allocates whenever a label's text changes, which conflicts with A4, and two renderers
would share one panel. *Change:* one renderer with pre-rendered fonts. *Fallback:* keep LVGL
confined to a private fixed memory pool.

**B4. Dirty rectangles need two corrections. (Done.)** Restoring one target's box erases part of any
neighbour overlapping it, so restore all boxes first, then redraw everything they touch. And
the *union* of scattered boxes is most of the screen, so push a merged list instead. Labels
and leader lines are also much larger than 24×24. A full-screen push takes 16.5 ms at 40 MHz,
so even the worst case fits in a 33 ms frame.

**B5. "Locked 30 fps" and "skip idle frames" contradict each other.** At 40 NM a jet moves
0.6 px/s; at 5 NM, 5 px/s. Most frames will rightly be skipped. *Change:* the test becomes
"p99 frame time under 33 ms with 40 targets under a synthetic stress replay".
Measured 2026-12-27 on a V1 board: p50 7.9 ms, p99 14.7 ms, 23% of one core, no late frames. With
live traffic at 40 NM: 0.5% of one core.

**B6. Do not reboot because the server is unreachable. (Done.)** As written, a weekend server outage
puts the board in a reboot cycle. *Change:* restart the Wi-Fi link with backoff; reboot only
for faults on the board itself.

**B7. (Done.) Debounce emergency squawks.** Feed age does not catch a corrupted code or a pilot
dialling through 7700. *Change:* require the code on several consecutive updates.

**B8. (Done.) Judge `local` by its data, not by HTTP 200.** A stalled receiver keeps serving the same
file. *Change:* unhealthy if its `now` stops advancing, and require a run of good polls
before failing back, so the source does not flap.

**B9. (Done.) One owner for the config drive at a time.** If the PC has the drive mounted while the
firmware writes logs to it, the file system corrupts. The brief also puts crash logs on the SD
card, which may be absent. *Change:* logs go to flash, held in memory while a PC has the
drive; the last good config is mirrored in NVS.

**B10. (Done, in every build.) Bring the 49.7-day wrap into the soak test.** Seven days cannot reach it, and FreeRTOS's
own tick is 32-bit at 1 kHz. *Change:* soak builds start the tick a few minutes before wrap.

**B11. Clock (shown from server time; setting the RTC comes later).** The PCF85063 drifts and the brief has no timezone. *Change:* correct it from
the server time in each frame, and show UTC unless you set a timezone.

**B13. Access control (done).** The shaper has no authentication, and offsets from home next to public
aircraft positions reveal the home location. *Change:* bind to the LAN only.

**B14. (Done.) OTA is one word in Phase 8.** *Change:* the board pulls from the shaper, checks its
signature, and rolls back if the new image fails its health check.

**B15. JSON has no comments**, but the brief asks for a commented `config.json`. **Done:**
`//` and `/* */` comments are allowed.

**B17. Ground traffic crowds out the sky.** Found on live data: near an airport the 40 nearest
aircraft are all parked. **Done:** left out unless `show_ground` is set.

**B18. The scope is 336 pixels wide, not the full 368.** At full width it leaves 80 pixels for the
status bar and the details of the selected aircraft together, which is not enough. **Done.**

**B19. Zoom is continuous**, any whole number from 5 to 160 NM, instead of six steps. Asked for on
2026-12-27 after using the board. **Done.**

**B20. The picture turns with the board.** Also asked for on 2026-12-27. The panel cannot swap its
axes, so each strip is turned in memory before it is sent; this costs no measurable time.
On its side the board has a layout of its own. **Done.**

**B21. The altitude band of an airspace entry is not used yet.** The brief makes it optional but
does not say what to compare it with: home has no altitude. For now only position and priority
decide. Left open.

**B22. Receiver and online source can be combined.** The brief allowed one source at a time. With an
antenna indoors that would hide every aircraft it does not hear, so by default the receiver now
supplies what it hears and the online source the rest. `use:` also offers either one alone, and the
brief's failover. **Done** (2026-12-31).
