// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import test from 'node:test';
import { distanceBearing, project, projectVelocity } from '../src/geo.js';
import { normalizeFeed } from '../src/normalize.js';
import { decodeFrame, encodeFrame, frameEtag } from '../src/protocol.js';
import { SYNTHETIC, stressFeed, syntheticFeed } from '../src/replay.js';
import { ScopeBuilder } from '../src/scope-builder.js';
import { ScopeState, utcOffsetMinutes } from '../src/scope-state.js';

const config = {
  home: { lat: 50, lon: 8 }, radius_nm: 160,
  altitude_palette: [{ below_ft: 10000, index: 4 }, { index: 9 }],
};
const aircraft = (over = {}) => ({
  icao: 0xabcdef, lat: 50.1, lon: 8, positionAgeS: 0, onGround: false, altitudeFt: 12000, speedKt: null, track: null,
  headingDeg: 90, verticalRateFpm: -640, squawk: 1234, category: 0xa3, callsign: 'ABC123', registration: 'D-ABCD', type: 'A20N',
  operator: '', military: false, ...over,
});
const near = (actual, expected, tolerance) => assert.ok(Math.abs(actual - expected) <= tolerance, `${actual} is not ${expected} ± ${tolerance}`);
const build = (list, over = {}, builder = new ScopeBuilder()) => {
  const feed = { now: 1, aircraft: list };
  builder.observe(feed, 0);
  return builder.build(feed, 0, { ...config, ...over });
};

test('every field sits at its documented offset', () => {
  const frame = encodeFrame({
    flags: { stale: true, watchlist: true }, sequence: 0x01020304, serverTime: 0x0a0b0c0d, feedAgeMs: 1500, total: 213, utcOffsetMin: -210,
    targets: [{
      icao: 0xabcdef, northM: 12340, eastM: -5670, velNorthMs: 123.4, velEastMs: -56.7, altitudeFt: 12000, verticalRateFpm: -640,
      squawk: 7700, headingDeg: 271, category: 0xa3, palette: 9, callsign: 'ABC123', registration: 'D-ABCD', type: 'A20N', ageS: 2.5,
      flags: { onGround: true, emergency: true, orbiting: true },
    }],
  });
  assert.equal(frame.toString('hex'), [
    '53434f50', '01', '05', '0100', '04030201', '0d0c0b0a', 'dc05', 'd500', '2eff', '0000',
    'efcdab00', 'd204', 'c9fd', 'd204', 'c9fd', 'e001', '80fd', '141e', '88', '45', 'a3', '09',
    '4142433132332020', '442d414243442020', '4132304e', '1900',
  ].join(''));
});

test('out-of-range and unknown values are clamped or marked, never wrapped', () => {
  const [t] = decodeFrame(encodeFrame({
    flags: {}, sequence: 1, serverTime: 0, feedAgeMs: 1e9, total: 1, utcOffsetMin: 0,
    targets: [{
      icao: 1, northM: 1e7, eastM: -1e7, velNorthMs: 0, velEastMs: 0, altitudeFt: null, verticalRateFpm: null, squawk: null,
      headingDeg: null, category: 0, palette: 0, callsign: 'TOOLONGCALL', registration: 'É-1', type: '', ageS: 1e6, flags: {},
    }],
  })).targets;
  assert.equal(t.northM, 327670);
  assert.equal(t.eastM, -327670);
  assert.deepEqual([t.altitudeFt, t.verticalRateFpm, t.squawk, t.headingDeg], [null, null, null, null]);
  assert.deepEqual([t.callsign, t.registration, t.ageS], ['TOOLONGC', ' -1', 6553.5]);
});

test('heading 359 wraps to 0 rather than overflowing into the unknown range', () => {
  const { targets } = build([aircraft({ headingDeg: 359.5 })]);
  assert.equal(decodeFrame(encodeFrame({ flags: {}, sequence: 1, serverTime: 0, feedAgeMs: 0, total: 1, utcOffsetMin: 0, targets })).targets[0].headingDeg, 0);
});

test('projection keeps true distance and bearing', () => {
  // One degree of latitude is 60 NM to within half a percent.
  const north = project(config.home, 51, 8);
  near(north.north / 1852, 60, 0.3);
  near(north.east, 0, 1);
  const { distance, bearing } = distanceBearing({ lat: 51.4706, lon: -0.461941 }, 40.6413, -73.7781);  // LHR to JFK
  near(distance / 1000, 5540, 15);
  near(bearing, 288, 1);
  const v = projectVelocity(config.home, 50, 8, 100, 90);
  near(v.east, 100, 0.01);
  near(v.north, 0, 0.01);
});

test('an old position is moved forward by its age', () => {
  const at = (positionAgeS) => build([aircraft({ lat: 50, lon: 8, speedKt: 360, track: 0, positionAgeS })]).targets[0];
  near(at(0).northM, 0, 1);
  near(at(10).northM, 360 / 3600 * 1852 * 10, 2);
  assert.equal(at(10).ageS, 10);
  assert.equal(build([aircraft({ positionAgeS: 61 })]).total, 0);
});

test('the cap keeps the nearest, but never drops an emergency or watchlist aircraft', () => {
  const crowd = Array.from({ length: 60 }, (_, i) => aircraft({ icao: i + 1, lat: 50 + (i + 1) * 0.01 }));
  crowd.push(aircraft({ icao: 1000, lat: 52, registration: 'G-WTCH' }));
  const { targets, total } = build(crowd, { watchlists: { registrations: ['g-wtch'] } });
  assert.equal(total, 61);
  assert.equal(targets.length, 40);
  assert.equal(targets.at(-1).icao, 1000);
  assert.deepEqual(targets.slice(0, 39).map((t) => t.icao), Array.from({ length: 39 }, (_, i) => i + 1));
});

test('the 40 nearest at 20 NM are the first entries at 160 NM', () => {
  const feed = syntheticFeed(config.home, 100).aircraft;
  const wide = build(feed).targets.filter((t) => t.distance <= 20 * 1852).map((t) => t.icao);
  assert.ok(wide.length > 3);
  assert.deepEqual(build(feed, { radius_nm: 20 }).targets.map((t) => t.icao), wide);
});

test('an emergency code counts only once it has been held', () => {
  const builder = new ScopeBuilder();
  const at = (now, squawk) => {
    const feed = { now, aircraft: [aircraft({ squawk })] };
    builder.observe(feed, now);
    return builder.build(feed, 0, config).targets[0].flags.emergency;
  };
  assert.equal(at(0, 1234), false);
  assert.equal(at(1000, 7700), false);
  assert.equal(at(2000, 1234), false);
  assert.equal(at(3000, 7700), false);
  assert.equal(at(6000, 7700), false);
  assert.equal(at(7000, 7700), true);
});

test('palette index', () => {
  const index = (over) => build([aircraft(over)]).targets[0].palette;
  assert.deepEqual([index({ altitudeFt: 9999 }), index({ altitudeFt: 10000 }), index({ altitudeFt: null }), build([aircraft({ onGround: true })], { show_ground: true }).targets[0].palette], [4, 9, 0, 1]);
});

test('aircraft on the ground are left out unless asked for', () => {
  const parked = [aircraft({ onGround: true })];
  assert.equal(build(parked).total, 0);
  assert.equal(build(parked, { show_ground: true }).total, 1);
});

test('feeds from readsb and from online sources normalize alike', () => {
  const raw = { hex: '4ca7b5', flight: 'RYR42KD ', lat: 1, lon: 2, seen_pos: 0.6, alt_baro: 'ground', squawk: '0042', category: 'A3', dbFlags: 1 };
  const a = normalizeFeed({ now: 1792670400.1, aircraft: [raw, { hex: 'abc123' }, { ...raw, hex: '~2ad111', squawk: '9999' }] });
  const b = normalizeFeed({ now: 1792670400100, ac: [raw] });
  assert.equal(a.now, b.now);
  assert.deepEqual(a.aircraft[0], b.aircraft[0]);
  assert.deepEqual([a.aircraft[0].squawk, a.aircraft[0].onGround, a.aircraft[0].altitudeFt, a.aircraft[0].military, a.aircraft[0].category], [42, true, null, true, 0xa3]);
  assert.equal(a.aircraft.length, 2);
  assert.deepEqual([a.aircraft[1].icao, a.aircraft[1].squawk], [0x012ad111, null]);
  assert.throws(() => normalizeFeed({ error: 'nope' }), /unexpected feed format/);
});

test('sequence and ETag follow the content, not the clock', () => {
  let now = 0;
  const state = new ScopeState(new ScopeBuilder(), config, { now: () => now, wall: () => 1_800_000_000_000 + now });
  const look = () => { const { frame, etag } = state.current(); return { ...decodeFrame(frame), etag, bytes: frame }; };
  const empty = look();
  assert.ok(empty.sequence >= 1_800_000_000);
  assert.deepEqual([empty.flags.stale, empty.count, empty.feedAgeMs], [true, 0, 65535]);
  state.ingest({ now: 1, aircraft: [aircraft()] });
  const first = look();
  now = 5000;
  state.tick();
  const later = look();
  assert.deepEqual([later.sequence, later.etag, later.feedAgeMs], [first.sequence, first.etag, 5000]);
  assert.equal(frameEtag(later.bytes), first.etag);
  state.ingest({ now: 2, aircraft: [aircraft()] });
  assert.notEqual(look().etag, first.etag, 'the same sky seen again is news too');
  now = 5000 + 16_000;
  state.tick();
  const stale = look();
  assert.equal(stale.flags.stale, true);
  assert.equal(stale.sequence, first.sequence + 2);
  assert.notEqual(stale.etag, first.etag);
});

test('utc offset follows daylight saving', () => {
  assert.equal(utcOffsetMinutes('UTC', 0), 0);
  assert.equal(utcOffsetMinutes('Europe/London', Date.UTC(2026, 6, 1)), 60);
  assert.equal(utcOffsetMinutes('America/St_Johns', Date.UTC(2026, 0, 1)), -210);
});

test('synthetic traffic exercises the cap, an emergency and a fading target', () => {
  const builder = new ScopeBuilder();
  let result;
  for (let s = 0; s <= 80; s += 1) {
    const feed = syntheticFeed(config.home, s);
    builder.observe(feed, s * 1000);
    result = builder.build(feed, 0, config);
  }
  assert.equal(result.targets.length, 40);
  assert.ok(result.total > 40);
  assert.equal(result.targets.find((t) => t.icao === SYNTHETIC.emergency).flags.emergency, true);
  near(result.targets.find((t) => t.icao === SYNTHETIC.fading).ageS, 30, 0.01);
});

test('stress traffic keeps 40 aircraft inside the closest range', () => {
  for (let s = 0; s < 120; s += 7) assert.equal(build(stressFeed(config.home, s).aircraft, { radius_nm: 5 }).total, 40);
});

test('the watchlist matches the airline as well as the owner', () => {
  const builder = new ScopeBuilder({ db: { lookup: () => ({ registration: '', type: '', operator: 'BIG LEASING LTD' }) } });
  builder.setAirlines(new Map([['VLG', 'Vueling Airlines']]));
  const listed = (operators) => build([aircraft({ callsign: 'VLG5AK' })], { watchlists: { operators } }, builder).targets[0].flags.watchlist;
  assert.deepEqual([listed(['vueling']), listed(['Big Leasing']), listed(['Ryanair']), listed([])], [true, true, false, false]);
});
