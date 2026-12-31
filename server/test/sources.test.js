// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import { mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { createServer } from 'node:http';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import test from 'node:test';
import { SourceError, localSource, onlineSource, queryArea } from '../src/http-source.js';
import { distanceBearing } from '../src/geo.js';
import { PROVIDERS } from '../src/providers.js';
import { SourceManager } from '../src/source-manager.js';
import { TokenBucket } from '../src/token-bucket.js';

test('the token bucket never saves up', () => {
  let now = 0;
  const bucket = new TokenBucket(1000, () => now);
  assert.equal(bucket.tryTake(), true);
  now = 999;
  assert.equal(bucket.tryTake(), false);
  now = 60_000;
  assert.deepEqual([bucket.tryTake(), bucket.tryTake()], [true, false]);
  const restarted = new TokenBucket(1000, () => now, { startEmpty: true });
  assert.equal(restarted.tryTake(), false, 'the process before this one may just have asked');
  now += 1000;
  assert.equal(restarted.tryTake(), true);
});

test('a receiver on this computer is read from its file', async (t) => {
  const dir = mkdtempSync(join(tmpdir(), 'receiver-'));
  t.after(() => rmSync(dir, { recursive: true }));
  const source = localSource({ url: `file://${dir}/aircraft.json` });
  await assert.rejects(source.poll(), /ENOENT/);
  writeFileSync(join(dir, 'aircraft.json'), JSON.stringify({ now: 1.5, messages: 9, aircraft: [{ hex: '40621d', lat: 52.2, lon: 3.9, seen_pos: 1 }] }));
  assert.equal((await source.poll()).aircraft[0].icao, 0x40621d);
  writeFileSync(join(dir, 'aircraft.json'), '{ "now": 1');
  await assert.rejects(source.poll(), /bad response/);
});

test('hammering a provider never sends more than one request a second', async (t) => {
  const arrivals = [];
  const upstream = createServer((req, res) => {
    arrivals.push(performance.now());
    const n = arrivals.length % 4;
    if (n === 0) return req.socket.destroy();  // forced reconnect
    if (n === 1) return res.writeHead(500).end();
    if (n === 2) return res.writeHead(302, { location: '/again' }).end();
    return res.end(JSON.stringify({ now: Date.now(), ac: [] }));
  });
  await new Promise((resolve) => { upstream.listen(0, '127.0.0.1', resolve); });
  t.after(() => { upstream.close(); upstream.closeAllConnections(); });
  const url = `http://127.0.0.1:${upstream.address().port}/`;
  const redirected = (_url, options) => fetch(url, options);

  let attempts = 0;
  const end = performance.now() + 6000;
  while (performance.now() < end) {
    // A new source each time is what a config reload does.
    const source = onlineSource({ provider: 'adsb_fi' }, () => ({ lat: 0, lon: 0, nm: 1 }), { fetch: redirected });
    attempts += 20;
    await Promise.allSettled(Array.from({ length: 20 }, () => source.poll()));
    await new Promise((resolve) => { setTimeout(resolve, 10); });
  }
  const gaps = arrivals.slice(1).map((at, i) => at - arrivals[i]);
  assert.ok(attempts > 2000, `only ${attempts} attempts`);
  assert.ok(arrivals.length >= 4 && arrivals.length <= 6, `${arrivals.length} requests`);
  assert.ok(Math.min(...gaps) >= 1000, `gap of ${Math.min(...gaps)} ms`);
});

test('the provider is told a rounded position whose circle still covers the real one', () => {
  for (const home of [{ lat: 51.449, lon: -0.451 }, { lat: 0.05, lon: 0.05 }, { lat: -33.949, lon: 151.151 }]) {
    const area = queryArea(home, 160);
    assert.match(area.lat, /^-?\d+\.\d$/);
    const off = distanceBearing(home, Number(area.lat), Number(area.lon)).distance / 1852;
    assert.ok(off + 160 <= area.nm, `${off} NM off, circle ${area.nm}`);
  }
  assert.match(PROVIDERS.flyitaly.url({ lat: '1.0', lon: '2.0', nm: 165 }), /dist\/306$/);
});

function harness(...specs) {
  let now = 0;
  const feeds = [];
  const sources = specs.map((spec) => ({ pollMs: 1000, onDemand: true, cooloffS: 300, failAfter: 3, calls: 0, ...spec }));
  for (const source of sources) {
    source.poll = async () => {
      source.calls += 1;
      const result = source.reply(now);
      if (result instanceof Error) throw result;
      return result;
    };
  }
  const manager = new SourceManager(sources, (feed) => feeds.push(feed.from), { now: () => now, wall: () => now });
  const run = async (seconds, { demand = true } = {}) => {
    for (let i = 0; i < seconds * 4; i += 1) {
      if (demand) manager.demand();
      await manager.step();
      now += 250;
    }
  };
  return { sources, manager, run, feeds, active: () => manager.status().active };
}
const ok = (from) => (now) => ({ from, now, aircraft: [] });
const local = (over) => ({ name: 'local', onDemand: false, cooloffS: 0, failAfter: 5, reply: ok('local'), ...over });
const online = (name, over) => ({ name, reply: ok(name), ...over });

test('local fails over after its limit and takes back over once steady', async () => {
  const h = harness(local(), online('fi'));
  await h.run(5);
  assert.equal(h.active(), 'local');
  assert.equal(h.sources[1].calls, 0);

  h.sources[0].reply = () => new SourceError('HTTP 502');
  await h.run(4);
  assert.equal(h.active(), 'local');
  await h.run(3);
  assert.equal(h.active(), 'fi');
  assert.match(h.manager.status().last_switch.reason, /local: HTTP 502/);

  h.sources[0].reply = ok('local');
  await h.run(5);
  assert.equal(h.active(), 'fi');
  h.sources[0].reply = () => new SourceError('blip');  // a blip restarts the count
  await h.run(1);
  h.sources[0].reply = ok('local');
  await h.run(8);
  assert.equal(h.active(), 'fi');
  await h.run(4);
  assert.equal(h.active(), 'local');
  assert.equal(h.feeds.at(-1), 'local');
});

test('a receiver that keeps serving the same file counts as failed', async () => {
  const h = harness(local(), online('fi'));
  await h.run(3);
  h.sources[0].reply = () => ({ from: 'local', now: 1, aircraft: [] });
  await h.run(10);
  assert.equal(h.active(), 'local');
  await h.run(10);
  assert.equal(h.active(), 'fi');
  assert.match(h.manager.status().last_switch.reason, /stopped updating/);
});

test('a 429 stops all requests until the cooling-off period ends', async () => {
  const h = harness(online('fi'), online('lol'));
  await h.run(3);
  h.sources[0].reply = () => new SourceError('HTTP 429', { limited: true, retryAfterS: 600 });
  await h.run(2);
  assert.equal(h.active(), 'lol');
  const calls = h.sources[0].calls;
  await h.run(590);
  assert.equal(h.sources[0].calls, calls);
  h.sources[0].reply = ok('fi');
  await h.run(15);
  assert.equal(h.active(), 'fi');
});

test('online sources are left alone when no board is asking', async () => {
  const h = harness(online('fi'));
  await h.run(60, { demand: false });
  assert.equal(h.sources[0].calls, 0);
  await h.run(1);
  assert.equal(h.sources[0].calls, 1);
  await h.run(240, { demand: false });
  assert.ok(h.sources[0].calls <= 92, `${h.sources[0].calls} calls`);
});

test('with every source down nothing is active and nothing crashes', async () => {
  const h = harness(online('fi', { reply: () => new SourceError('timed out') }));
  await h.run(60);
  assert.equal(h.active(), null);
  assert.equal(h.sources[0].calls, 3);
});

test('a recovered receiver is used at once when nothing else works', async () => {
  const h = harness(local({ reply: () => new SourceError('HTTP 502') }));
  await h.run(10);
  assert.equal(h.active(), null);
  h.sources[0].reply = ok('local');
  await h.run(2);
  assert.equal(h.active(), 'local');
  assert.equal(h.feeds.at(-1), 'local');
});
