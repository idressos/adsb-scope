// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import { connect } from 'node:net';
import test from 'node:test';
import { airlineCode } from '../src/airlines.js';
import { createHttpServer } from '../src/http-server.js';
import { RouteLookup } from '../src/routes.js';
import { ScopeBuilder } from '../src/scope-builder.js';
import { ScopeState } from '../src/scope-state.js';

test('airline prefixes are told from registrations', () => {
  assert.deepEqual(['BAW123', 'VLG5AK', 'DEHLA', 'N123AB', 'SXDGY', 'AB1', ''].map(airlineCode), ['BAW', 'VLG', null, null, null, null, null]);
});

test('routes are looked up once, remembered, and never waited for', async () => {
  const urls = [];
  let now = 0;
  const replies = { BAW1: { _airport_codes_iata: 'LHR-JFK' }, BAW2: { _airport_codes_iata: 'unknown' } };
  const routes = new RouteLookup({
    now: () => now,
    fetch: async (url) => {
      urls.push(url);
      const callsign = /(\w+)\.json$/.exec(url)[1];
      if (callsign === 'BAW9') throw new Error('offline');
      return replies[callsign] ? new Response(JSON.stringify(replies[callsign])) : new Response('', { status: 404 });
    },
  });
  for (const callsign of ['BAW1', 'BAW2', 'BAW3', 'BAW9']) {
    assert.equal(routes.get(callsign), null);
    await routes.settled(callsign);
  }
  assert.equal(urls[0], 'https://vrs-standing-data.adsb.lol/routes/BA/BAW1.json');
  assert.deepEqual(['BAW1', 'BAW2', 'BAW3', 'BAW9'].map((c) => routes.get(c)), ['LHR-JFK', null, null, null]);
  assert.equal(routes.get('GABCD'), null);
  assert.equal(urls.length, 4);
  now = 11 * 60_000;
  routes.get('BAW3');
  routes.get('BAW9');
  assert.equal(urls.length, 5, 'only the failed one is tried again');
});

test('/flight describes one aircraft in the form the board can read', async (t) => {
  const builder = new ScopeBuilder({
    db: { lookup: () => ({ registration: 'EC-MLE', type: 'A320', typeName: 'AIRBUS "A-320" Zürich', operator: 'SOMEONE PRIVATE', military: false }) },
    routes: { get: () => 'BCN-ATH' },
  });
  builder.setAirlines(new Map([['VLG', 'Vueling Airlines']]));
  let now = 0;
  const state = new ScopeState(builder, { home: { lat: 50, lon: 8 }, radius_nm: 160 }, { now: () => now, wall: () => 0 });
  state.ingest({ now: 1, aircraft: [{
    icao: 0x345206, lat: 50.5, lon: 8, positionAgeS: 0, onGround: false, altitudeFt: 35000, speedKt: 450.4, track: 0, headingDeg: 0,
    verticalRateFpm: null, squawk: 42, category: 0, callsign: 'VLG5AK', registration: '', type: '', operator: '', military: null,
  }] });
  const server = createHttpServer({ state, demand() {}, health: () => ({}) });
  await new Promise((resolve) => { server.listen(0, '127.0.0.1', resolve); });
  t.after(() => server.close());
  const get = (path) => fetch(`http://127.0.0.1:${server.address().port}${path}`);
  const response = await get('/flight/345206');
  const text = await response.text();
  assert.equal(Number(response.headers.get('content-length')), text.length);
  assert.deepEqual(JSON.parse(text), {
    icao24: '345206', callsign: 'VLG5AK', registration: 'EC-MLE', type: 'A320', type_name: 'AIRBUS  A-320  Zurich', operator: 'Vueling Airlines',
    route: 'BCN-ATH', distance_nm: 30, bearing_deg: 0, speed_kt: 450, altitude_ft: 35000, vertical_rate_fpm: null, squawk: '0042',
  });
  assert.ok(!/\\|[^\x20-\x7e]/.test(text));
  assert.equal((await get('/flight/~345206')).status, 404);
  assert.equal((await get('/flight/nothex')).status, 404);
  now = 61_000;
  assert.equal((await get('/flight/345206')).status, 404);
});

test('no request can take the server down', async (t) => {
  const state = { current() { throw new Error('broken'); }, flight: () => null };
  const server = createHttpServer({ state, demand() {}, health: () => ({}) });
  await new Promise((resolve) => { server.listen(0, '127.0.0.1', resolve); });
  t.after(() => { server.close(); server.closeAllConnections(); });
  t.mock.method(console, 'log', () => {});
  const raw = (line) => new Promise((resolve, reject) => {
    const socket = connect(server.address().port, '127.0.0.1', () => socket.write(`${line}\r\nHost: x\r\nConnection: close\r\n\r\n`));
    let text = '';
    socket.on('data', (data) => { text += data; });
    socket.on('close', () => resolve(Number(text.split(' ')[1])));
    socket.on('error', reject);
  });
  assert.equal(await raw('GET // HTTP/1.1'), 400);
  assert.equal(await raw('GET /scope.bin HTTP/1.1'), 500);
  assert.equal(await raw('GET /health HTTP/1.1'), 200);
});
