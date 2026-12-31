#!/usr/bin/env node
// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0
//
// Shows how well the antenna is doing, live, for finding it a better place. Ctrl-C to stop.
import { readFileSync } from 'node:fs';
import { parse } from '../server/node_modules/yaml/dist/index.js';
import { NM_M, distanceBearing } from '../server/src/geo.js';

const FILE = process.argv[2] ?? '/run/readsb/aircraft.json';
const { home } = parse(readFileSync(new URL('../server/config/config.yaml', import.meta.url), 'utf8'));
const WINDOW_S = 60;
const samples = [];
let farthest = 0;

function look() {
  let feed;
  try {
    feed = JSON.parse(readFileSync(FILE, 'utf8'));
  } catch {
    console.log('The receiver is not running. Start it with: scripts/setup-receiver.sh resume');
    return;
  }
  if (samples.length && feed.messages < samples.at(-1).messages) samples.length = 0;  // it was restarted
  samples.push({ now: feed.now, messages: feed.messages });
  while (feed.now - samples[0].now > WINDOW_S) samples.shift();
  const seconds = feed.now - samples[0].now;
  const rate = seconds > 0 ? ((feed.messages - samples[0].messages) / seconds) * 60 : 0;
  const heard = feed.aircraft.filter((a) => a.seen < WINDOW_S).map((a) => ({
    ...a, nm: a.lat === undefined ? null : distanceBearing(home, a.lat, a.lon).distance / NM_M,
  })).sort((a, b) => (a.nm ?? 999) - (b.nm ?? 999));
  farthest = Math.max(farthest, ...heard.map((a) => a.nm ?? 0));

  if (process.stdout.isTTY) console.clear();
  console.log(`Aircraft in the last minute: ${heard.length}    messages a minute: ${rate.toFixed(0)}    farthest so far: ${farthest.toFixed(0)} NM`);
  console.log(`${'#'.repeat(Math.min(60, Math.ceil(rate / 50)))}\n`);
  console.log('Flight    Altitude  Distance  Signal');
  for (const a of heard.slice(0, 25)) {
    console.log(`${(a.flight ?? a.hex).trim().padEnd(9)} ${String(a.alt_baro ?? '-').padStart(8)}  ${a.nm === null ? '       -' : `${a.nm.toFixed(0).padStart(5)} NM`}  ${a.rssi} dB`);
  }
}
look();
setInterval(look, 2000);
