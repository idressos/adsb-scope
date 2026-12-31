// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import test from 'node:test';
import Ajv from 'ajv/dist/2020.js';
import { parse, stringify } from 'yaml';
import { parseConfig } from '../src/config.js';

const read = (path) => readFileSync(new URL(path, import.meta.url), 'utf8');
const example = () => parse(read('../config/config.example.yaml'));
const check = (config) => parseConfig(stringify(config));
const airspace = (entry) => ({ ...example(), airspaces: [{ icao: 'XXXX', priority: 1, frequencies: [], ...entry }] });
const circle = { center: { lat: 1, lon: 2 }, radius_nm: 5 };
const polygon = { polygon: [[1, 2], [3, 4], [5, 6]] };

test('the example config is valid', () => { check(example()); });

test('online sources: known providers only, and a key where one is needed', () => {
  const online = (entry) => ({ ...example(), sources: { online: [entry] } });
  check(online({ provider: 'adsb_fi' }));
  check(online({ provider: 'flyitaly', api_key: 'k' }));
  assert.throws(() => check(online({ provider: 'opensky' })), /provider/);
  assert.throws(() => check(online({ provider: 'flyitaly' })), /needs an api_key/);
  assert.throws(() => check(online({ provider: 'airplanes_live', api_key: '' })), /needs an api_key/);
  assert.throws(() => check(online({ provider: 'adsb_fi', poll_ms: 999 })), /poll_ms/);
});

test('each way of using the sources needs the ones it names', () => {
  const sources = (over) => check({ ...example(), sources: over });
  const local = { url: 'file:///run/readsb/aircraft.json' };
  const online = [{ provider: 'adsb_fi' }];
  for (const use of ['combined', 'receiver', 'online', 'failover']) sources({ use, local, online });
  sources({ local, online });
  assert.throws(() => sources({ use: 'receiver', online }), /no local source/);
  assert.throws(() => sources({ use: 'online', local }), /no online source/);
  assert.throws(() => sources({ use: 'both', local, online }), /use/);
});

test('an unknown timezone is rejected', () => {
  assert.throws(() => check({ ...example(), timezone: 'Mars/Base' }), /timezone/);
});

test('airspace takes a circle or a polygon, not both or neither', () => {
  check(airspace({ geometry: circle }));
  check(airspace({ geometry: polygon }));
  assert.throws(() => check(airspace({ geometry: { ...circle, ...polygon } })));
  assert.throws(() => check(airspace({ geometry: {} })));
});

test('the frequency placeholder is rejected if left in', () => {
  assert.throws(() => check(airspace({ geometry: circle, frequencies: [{ label: 'x', khz: 0 }] })), /khz/);
});

const board = new Ajv({ allErrors: true }).compile(JSON.parse(read('../../firmware/config/config.schema.json')));
// Whole-line comments only, which is all the default file uses.
const boardDefault = () => JSON.parse(read('../../firmware/config/config.default.json').replace(/^\s*\/\/.*$/gm, ''));

test('the board default config is valid', () => {
  assert.ok(board(boardDefault()), JSON.stringify(board.errors));
});

test('the board config rejects bad values', () => {
  for (const [section, key, value] of [
    ['display', 'default_range_nm', 161], ['wifi', 'password', 'short'], ['server', 'poll_ms', 100],
  ]) {
    const config = boardDefault();
    config[section][key] = value;
    assert.equal(board(config), false, `${section}.${key}`);
  }
});
