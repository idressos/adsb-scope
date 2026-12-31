// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import test from 'node:test';
import { Combiner } from '../src/combiner.js';
import { ScopeBuilder } from '../src/scope-builder.js';
import { ScopeState } from '../src/scope-state.js';

const aircraft = (icao, over = {}) => ({
  icao, lat: 50, lon: 8, positionAgeS: 0, onGround: false, altitudeFt: 10000, speedKt: null, track: null, headingDeg: null, verticalRateFpm: null,
  squawk: 1000, category: 0, callsign: '', registration: '', type: '', operator: '', military: null, ...over,
});

test('two pictures become one: the fresher report wins, the other fills the gaps', () => {
  const pictures = [];
  const combiner = new Combiner((all, news) => pictures.push([all, news]));
  combiner.add('online', { now: 100, aircraft: [
    aircraft(1, { callsign: 'BOTH1', registration: 'D-ABCD', positionAgeS: 1, altitudeFt: 9000 }), aircraft(2, { callsign: 'FAR' }),
  ] }, 0);
  combiner.add('receiver', { now: 102, aircraft: [aircraft(1, { positionAgeS: 0.2, altitudeFt: 9400, lat: 50.1 }), aircraft(3)] }, 2000);
  const [all, news] = pictures.at(-1);
  const by = Object.fromEntries(all.aircraft.map((a) => [a.icao, a]));
  assert.deepEqual(Object.keys(by), ['1', '2', '3']);
  assert.deepEqual([by[1].lat, by[1].altitudeFt, by[1].positionAgeS, by[1].callsign, by[1].registration], [50.1, 9400, 0.2, 'BOTH1', 'D-ABCD']);
  assert.equal(by[2].positionAgeS, 2, 'an online position has aged since it came');
  assert.deepEqual(news.aircraft.map((a) => a.icao), [1, 3]);
  assert.deepEqual(combiner.counts(2000), { online: { aircraft: 2, only_here: 1 }, receiver: { aircraft: 2, only_here: 1 } });

  // The receiver loses sight of it: the online position takes over once it is the newer one.
  combiner.add('receiver', { now: 104, aircraft: [aircraft(1, { positionAgeS: 30, lat: 50.1 })] }, 4000);
  assert.equal(pictures.at(-1)[0].aircraft.find((a) => a.icao === 1).lat, 50);
  assert.deepEqual(combiner.combined(61_000).aircraft.map((a) => a.icao), [1], 'a source silent for a minute no longer counts');
  assert.deepEqual(combiner.combined(65_000).aircraft, []);
});

test('an aircraft on the ground is not given an altitude', () => {
  const combiner = new Combiner(() => {});
  combiner.add('online', { now: 1, aircraft: [aircraft(1, { positionAgeS: 5 })] }, 0);
  combiner.add('receiver', { now: 1, aircraft: [aircraft(1, { onGround: true, altitudeFt: null })] }, 0);
  assert.equal(combiner.combined(0).aircraft[0].altitudeFt, null);
});

test('one bad online report seen again and again raises no emergency', () => {
  let now = 0;
  const state = new ScopeState(new ScopeBuilder(), { home: { lat: 50, lon: 8 }, radius_nm: 160 }, { now: () => now, wall: () => 0 });
  const combiner = new Combiner((all, news) => state.ingest(all, news));
  const emergency = () => (state.current().frame.readUInt8(5) & 2) !== 0;
  const online = (squawk) => combiner.add('online', { now: now / 1000, aircraft: [aircraft(1, { squawk })] }, now);
  const receiver = () => combiner.add('receiver', { now: now / 1000, aircraft: [aircraft(2)] }, now);
  online(7700);
  for (now = 1000; now <= 12_000; now += 1000) { receiver(); assert.equal(emergency(), false, `${now} ms`); }
  online(7700);
  assert.equal(emergency(), true, 'the second report confirms it');
  for (now = 13_000; now <= 30_000; now += 1000) receiver();
  assert.equal(emergency(), false, 'the online source went quiet: too old to alarm anyone');
});
