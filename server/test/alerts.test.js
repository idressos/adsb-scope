// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import test from 'node:test';
import { NO_AIRSPACE, airspaceAt } from '../src/airspace.js';
import { Behaviour } from '../src/behaviour.js';
import { NM_M, advance } from '../src/geo.js';

const report = (over) => ({ verticalRateFpm: 0, altitudeFt: 20000, onGround: false, track: 0, lat: 50, lon: 8, ...over });

test('a rapid descent has to last, and to be high enough', () => {
  const run = (rates, altitudeFt = 20000) => {
    const b = new Behaviour();
    return rates.map((verticalRateFpm, i) => { b.update(report({ verticalRateFpm, altitudeFt }), i * 1000); return b.rapidDescent; });
  };
  assert.equal(run(Array(6).fill(-6000)).at(-1), true);
  assert.equal(run(Array(5).fill(-6000)).at(-1), false);
  assert.ok(!run([-6000, -6000, -6000, 0, -6000, -6000, -6000, -6000]).includes(true), 'one odd reading starts the count again');
  assert.ok(!run(Array(60).fill(-3500)).includes(true));
  assert.ok(!run(Array(60).fill(-6000), 2000).includes(true));
  assert.equal(run([...Array(8).fill(-6000), 0]).at(-1), false);
});

// Fly for some minutes, turning `rate` degrees a second at 200 knots; reports whether it was ever flagged, and when.
function fly(legs, stepS = 2) {
  const b = new Behaviour();
  let at = { lat: 50, lon: 8 }, track = 350, now = 0, first = null;
  for (const [seconds, rate] of legs) {
    for (let s = 0; s < seconds; s += stepS) {
      track = (track + rate * stepS + 360) % 360;
      at = advance(at.lat, at.lon, (200 * NM_M) / 3600, track, stepS);
      now += stepS * 1000;
      b.update(report({ ...at, track }), now);
      if (b.orbiting) first ??= now / 1000;
    }
  }
  return { first, last: b.orbiting };
}

test('circling is noticed after two full turns, either way round', () => {
  for (const rate of [3, -3]) {
    const { first } = fly([[600, rate]]);
    assert.ok(first >= 240 && first <= 280, `${first} s`);
  }
  assert.ok(fly([[600, 3]], 12).first, 'also when reports are 12 s apart');
});

test('a holding pattern counts; ordinary turns and S-bends do not', () => {
  const hold = Array.from({ length: 4 }, () => [[60, 0], [60, 3], [60, 0], [60, 3]]).flat();
  assert.ok(fly(hold).first);
  assert.equal(fly([[300, 0], [30, 3], [120, 0], [60, 3], [300, 0]]).first, null);
  assert.equal(fly(Array.from({ length: 20 }, (_, i) => [30, i % 2 ? 3 : -3])).first, null);
  assert.equal(fly([[600, 3], [1500, 0]]).last, false, 'forgotten once it has flown on');
});

test('airspace is only ever what the config says', () => {
  const home = { lat: 50, lon: 8 };
  const circle = (over) => ({ icao: 'AAAA', geometry: { center: { lat: 50.1, lon: 8 }, radius_nm: 20 }, priority: 1, frequencies: [], ...over });
  const box = { polygon: [[49, 7], [49, 9], [51, 9], [51, 7]] };
  assert.deepEqual(airspaceAt([], home), NO_AIRSPACE);
  assert.deepEqual(airspaceAt(undefined, home), NO_AIRSPACE);
  assert.deepEqual(airspaceAt([circle()], home), { ...NO_AIRSPACE, icao: 'AAAA' });
  assert.deepEqual(airspaceAt([circle()], { lat: 52, lon: 8 }), NO_AIRSPACE);
  const listed = circle({ icao: 'BBBB', geometry: box, priority: 5, frequencies: [{ label: 'X', khz: 118005 }, { label: 'Y', khz: 121500 }, { label: 'Z', khz: 130000 }] });
  assert.deepEqual(airspaceAt([circle(), listed, circle({ icao: 'CCCC' })], home), { icao: 'BBBB', label1: 'X', freq1: '118.005', label2: 'Y', freq2: '121.500' });
  assert.equal(airspaceAt([listed], { lat: 50, lon: 9.5 }).icao, '');
});
