// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

// readsb, dump1090-fa and adsb.fi describe an aircraft with the same field names. They
// differ in the envelope: `aircraft` or `ac`, and `now` in seconds or milliseconds.
import { NON_ICAO } from './protocol.js';

const number = (value) => (Number.isFinite(value) ? value : null);
const text = (value) => (typeof value === 'string' ? value.trim() : '');

export function normalizeFeed(body) {
  const list = body?.aircraft ?? body?.ac;
  if (!Array.isArray(list) || !Number.isFinite(body.now)) throw new Error('unexpected feed format');
  return {
    now: body.now > 1e11 ? body.now / 1000 : body.now,
    aircraft: list.map(normalizeAircraft).filter(Boolean),
  };
}

function normalizeAircraft(a) {
  const hex = /^(~?)([0-9a-f]{6})$/i.exec(text(a.hex));
  const lat = number(a.lat);
  const lon = number(a.lon);
  // Address 000000 is what a badly set up transponder sends. The board uses 0 for "none".
  if (!hex || hex[2] === '000000' || lat === null || lon === null) return null;
  const squawk = text(a.squawk);
  const category = text(a.category);
  return {
    icao: parseInt(hex[2], 16) | (hex[1] ? NON_ICAO : 0),
    lat,
    lon,
    positionAgeS: Math.max(0, number(a.seen_pos) ?? 0),
    onGround: a.alt_baro === 'ground',
    altitudeFt: number(a.alt_baro),
    speedKt: number(a.gs),
    track: number(a.track),
    headingDeg: number(a.true_heading) ?? number(a.track) ?? number(a.mag_heading),
    verticalRateFpm: number(a.baro_rate) ?? number(a.geom_rate),
    squawk: /^[0-7]{4}$/.test(squawk) ? parseInt(squawk, 10) : null,
    category: /^[A-D][0-7]$/.test(category) ? parseInt(category, 16) : 0,
    callsign: text(a.flight),
    registration: text(a.r),
    type: text(a.t),
    operator: text(a.ownOp),
    military: Number.isInteger(a.dbFlags) ? (a.dbFlags & 1) === 1 : null,
  };
}
