// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

import { createWriteStream, readFileSync } from 'node:fs';
import { NM_M, advance } from './geo.js';

export function createRecorder(path) {
  const out = createWriteStream(path);
  const start = performance.now();
  return {
    write: (feed) => out.write(`${JSON.stringify({ t: Math.round(performance.now() - start), feed })}\n`),
    close: () => new Promise((resolve) => { out.end(resolve); }),
  };
}

// Plays a recording forever. Returns a stop function.
export function replayFile(path, onFeed) {
  const entries = readFileSync(path, 'utf8').split('\n').filter(Boolean).map((line) => JSON.parse(line));
  if (entries.length === 0) throw new Error(`${path} is empty`);
  let i = 0;
  let timer;
  const next = () => {
    onFeed(entries[i].feed);
    const wait = i + 1 < entries.length ? entries[i + 1].t - entries[i].t : 1000;
    i = (i + 1) % entries.length;
    timer = setTimeout(next, Math.max(50, wait));
  };
  next();
  return () => clearTimeout(timer);
}

// Made-up traffic for work without a receiver or a connection: 60 aircraft circling at
// all distances, one of them squawking 7700 and one that keeps losing contact.
export const SYNTHETIC = { count: 60, emergency: 0xf00005, fading: 0xf00007 };

export function syntheticFeed(home, seconds) {
  const aircraft = Array.from({ length: SYNTHETIC.count }, (_, i) => {
    const icao = 0xf00000 + i;
    const parked = i % 20 === 19;
    const speedKt = parked ? 0 : 120 + ((i * 37) % 380);
    const centre = advance(home.lat, home.lon, 1, (i * 137.5) % 360, (2 + (i * 150) / SYNTHETIC.count) * NM_M);
    const orbitM = (1.5 + (i % 7)) * NM_M;
    // The fading aircraft goes silent for the last 40 s of every 90 s.
    const cycle = seconds % 90;
    const positionAgeS = icao === SYNTHETIC.fading && cycle > 50 ? cycle - 50 : 0.4;
    const angle = i * 50 + (((speedKt * NM_M) / 3600) * (seconds - positionAgeS) / orbitM) * (180 / Math.PI);
    const { lat, lon } = parked ? centre : advance(centre.lat, centre.lon, 1, angle % 360, orbitM);
    return {
      icao, lat, lon, positionAgeS, onGround: parked, altitudeFt: parked ? null : 1000 + ((i * 2700) % 41000),
      speedKt, track: (angle + 90) % 360, headingDeg: (angle + 90) % 360, verticalRateFpm: ((i % 5) - 2) * 800,
      squawk: icao === SYNTHETIC.emergency ? 7700 : 1000 + (i % 8), category: 0xa3, callsign: `TEST${i}`,
      registration: `T-${String(i).padStart(4, '0')}`, type: ['A20N', 'B738', 'C172', 'A388'][i % 4], operator: '', military: false,
    };
  });
  return { now: seconds, aircraft };
}

// The hardest case for the display: 40 fast aircraft, all within 5 NM, so that at the closest
// zoom something moves in nearly every frame.
export function stressFeed(home, seconds) {
  const aircraft = syntheticFeed(home, 0).aircraft.slice(0, 40).map((a, i) => {
    const centre = advance(home.lat, home.lon, 1, (i * 137.5) % 360, Math.sqrt(i / 40) * 3.5 * NM_M);
    const orbitM = (0.5 + (i % 5) * 0.2) * NM_M;
    const speedKt = 480;
    const angle = i * 50 + (((speedKt * NM_M) / 3600) * seconds / orbitM) * (180 / Math.PI);
    const { lat, lon } = advance(centre.lat, centre.lon, 1, angle % 360, orbitM);
    const track = (angle + 90) % 360;
    return { ...a, lat, lon, positionAgeS: 0, onGround: false, altitudeFt: 1000 + i * 1000, speedKt, track, headingDeg: track, squawk: 1000 };
  });
  return { now: seconds, aircraft };
}

export function replaySynthetic(home, onFeed, feedAt = syntheticFeed) {
  const start = performance.now();
  const send = () => onFeed(feedAt(home(), (performance.now() - start) / 1000));
  send();
  const timer = setInterval(send, 1000);
  return () => clearInterval(timer);
}
