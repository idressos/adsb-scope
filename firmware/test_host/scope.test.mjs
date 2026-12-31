// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

// Runs the firmware's own scope logic and network client on this PC, fed by the real
// server code.
import assert from 'node:assert/strict';
import { execFileSync, spawn } from 'node:child_process';
import { mkdtempSync, rmSync } from 'node:fs';
import { createServer } from 'node:net';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { createInterface } from 'node:readline';
import test, { after } from 'node:test';
import { createHttpServer } from '../../server/src/http-server.js';
import { MAX_TARGETS, encodeFrame } from '../../server/src/protocol.js';
import { syntheticFeed } from '../../server/src/replay.js';
import { ScopeBuilder } from '../../server/src/scope-builder.js';

const here = (path) => new URL(path, import.meta.url).pathname;
const dir = mkdtempSync(join(tmpdir(), 'scope-test-'));
after(() => rmSync(dir, { recursive: true }));
const cli = join(dir, 'cli');
execFileSync(process.env.CC ?? 'cc', [
  '-std=gnu17', '-Wall', '-Wextra', '-Werror', '-g', '-fsanitize=address,undefined', '-fno-sanitize-recover', '-I', here('../components/scope_core/include'),
  '-I', here('../components/scope_proto/include'), here('scope_cli.c'), here('../components/scope_core/scope_core.c'),
  ...['scope_http.c', 'gesture.c', 'flat_json.c', 'orientation.c', 'alert.c'].map((f) => here(`../components/scope_core/${f}`)), '-o', cli,
], { stdio: 'inherit' });

function board(t) {
  const child = spawn(cli, { stdio: ['pipe', 'pipe', 'inherit'] });
  t.after(() => child.kill());
  const lines = createInterface({ input: child.stdout })[Symbol.asyncIterator]();
  const ask = async (command) => {
    child.stdin.write(`${command}\n`);
    const { value, done } = await lines.next();
    assert.ok(!done, `the program stopped at: ${command.slice(0, 60)}`);
    return JSON.parse(value.replace('ok', '"ok"'));
  };
  return {
    accept: (ms, frame, newLink = false) => ask(`accept ${ms} ${Number(newLink)} ${frame.toString('hex')}`),
    layout: (ms) => ask(`layout ${ms}`),
    range: (nm) => ask(`range ${nm}`),
    fetch: (port, path = '') => ask(`fetch ${port} ${path}`),
    ask,
  };
}
const target = (over = {}) => ({
  icao: 1, northM: 0, eastM: 0, velNorthMs: 0, velEastMs: 0, altitudeFt: 1000, verticalRateFpm: 0, squawk: 1000, headingDeg: 0,
  category: 0, palette: 4, callsign: 'ABC123', registration: '', type: '', ageS: 0, flags: {}, ...over,
});
const frame = (sequence, targets, over = {}) => encodeFrame({
  flags: {}, sequence, serverTime: 0, feedAgeMs: 0, total: targets.length, utcOffsetMin: 0, targets, ...over,
});
const ACCEPTED = 0, DUPLICATE = 1, OUT_OF_ORDER = 2, MALFORMED = 3;
const NM = 1852;

test('sequence rules', async (t) => {
  const b = board(t);
  assert.equal(await b.accept(0, frame(0xfffffffe, [])), ACCEPTED);
  assert.equal(await b.accept(1000, frame(0xfffffffe, [])), DUPLICATE);
  assert.equal(await b.accept(2000, frame(0xffffffff, [])), ACCEPTED);
  assert.equal(await b.accept(3000, frame(0, [])), ACCEPTED, 'wraps past the largest number');
  assert.equal(await b.accept(4000, frame(0xffffffff, [])), OUT_OF_ORDER);
  assert.equal(await b.accept(5000, frame(0xf0000000, []), true), ACCEPTED, 'a new connection starts afresh');
  assert.equal(await b.accept(6000, frame(5, [])), ACCEPTED);
  assert.equal(await b.accept(15_900, frame(1, [])), OUT_OF_ORDER);
  assert.equal(await b.accept(16_100, frame(1, [])), ACCEPTED, 'after 10 s anything newer than nothing is welcome');
});

test('malformed frames are dropped whole', async (t) => {
  const b = board(t);
  const good = frame(1, [target()]);
  const broken = [good.subarray(0, -1), Buffer.concat([good, Buffer.alloc(1)]), Buffer.alloc(0), good.subarray(0, 10)];
  for (const [offset, value] of [[0, 0], [4, 2], [6, 2], [6, 41]]) {
    const copy = Buffer.from(good);
    copy[offset] = value;
    broken.push(copy);
  }
  for (const bytes of broken) assert.equal(await b.accept(0, bytes), MALFORMED);
  assert.equal(await b.accept(0, good), ACCEPTED);
});

test('positions land on the right pixel at every range', async (t) => {
  const b = board(t);
  await b.accept(0, frame(1, [target({ northM: 4 * NM, eastM: -2.5 * NM })]));
  for (const nm of [5, 10, 20, 40, 80, 160]) {
    await b.range(nm);
    const [item] = await b.layout(0);
    assert.deepEqual([item.x, item.y], [184 - Math.round((168 * 2.5) / nm), 200 - Math.round((168 * 4) / nm)], `${nm} NM`);
  }
});

test('targets move between frames and glide onto corrections', async (t) => {
  const b = board(t);
  await b.range(5);  // 55 m to a pixel
  await b.accept(0, frame(1, [target({ velEastMs: 250 })]));
  const x = async (ms) => (await b.layout(ms))[0].x - 184;
  assert.equal(await x(0), 0);
  assert.equal(await x(1000), Math.round((250 * 168) / (5 * NM)));
  // The next frame says the aircraft is 1 km further on than expected.
  await b.accept(1000, frame(2, [target({ eastM: 1250, velEastMs: 250 })]));
  assert.equal(await x(1000), 5, 'no jump at the moment the frame arrives');
  const path = [];
  for (let ms = 1000; ms <= 1300; ms += 33) path.push(await x(ms));
  assert.deepEqual([...path].sort((p, q) => p - q), path, 'moves steadily');
  assert.equal(await x(1300), Math.round(((1250 + 75) * 168) / (5 * NM)));
});

test('a silent target dims at 15 s and goes at 60 s, and one left out of a frame goes at once', async (t) => {
  const b = board(t);
  await b.accept(0, frame(1, [target({ ageS: 5 }), target({ icao: 2, eastM: 9000 })]));
  const state = async (ms) => (await b.layout(ms)).filter((i) => i.icao === 1).map((i) => i.coasting)[0];
  assert.deepEqual([await state(9900), await state(10_100), await state(54_900), await state(55_100)], [0, 1, 1, undefined]);
  await b.accept(56_000, frame(2, [target()]));
  assert.deepEqual((await b.layout(56_000)).map((i) => i.icao), [1]);
});

test('labels never overlap, stay put, and an emergency always has one', async (t) => {
  const b = board(t);
  const home = { lat: 50, lon: 8 };
  const builder = new ScopeBuilder();
  let hops = 0, seen = 0, previous = new Map();
  for (let s = 0; s < 60; s += 1) {
    const feed = syntheticFeed(home, s);
    builder.observe(feed, s * 1000);
    const { targets } = builder.build(feed, 0, { home, radius_nm: 160 });
    const stack = Array.from({ length: 5 }, (_, i) => target({ icao: 900 + i, eastM: 30_000 + i * 300, callsign: `STACK${i}`, flags: { emergency: i === 4 } }));
    const all = [...targets.slice(0, MAX_TARGETS - 5), ...stack];
    assert.equal(await b.accept(s * 1000, frame(s + 1, all)), ACCEPTED);
    const items = await b.layout(s * 1000);
    const boxes = items.map((i) => i.labelBox).filter((box) => box[2] > box[0]);
    boxes.forEach((p, i) => boxes.slice(i + 1).forEach((q) => {
      assert.ok(p[0] >= q[2] || q[0] >= p[2] || p[1] >= q[3] || q[1] >= p[3], `${p} overlaps ${q} at ${s} s`);
    }));
    for (const { icao, slot, box, labelBox: l, x, y } of items) {
      if (icao === 904) assert.notEqual(slot, 4);
      else if (l[2] > l[0]) {
        for (const o of items) {
          assert.ok(o.icao === icao || o.x + 8 <= l[0] || o.x - 8 >= l[2] || o.y + 8 <= l[1] || o.y - 8 >= l[3], `label of ${icao} covers ${o.icao}`);
        }
      }
      if (l[2] > l[0]) assert.ok(box[0] <= l[0] && box[1] <= l[1] && box[2] >= l[2] && box[3] >= l[3]);
      assert.ok((x - 184) ** 2 + (y - 200) ** 2 <= 168 ** 2 + 340);
      if (previous.has(icao)) { seen += 1; hops += previous.get(icao) !== slot; }
    }
    previous = new Map(items.map((i) => [i.icao, i.slot]));
  }
  assert.ok(hops / seen < 0.05, `${hops} of ${seen} labels changed side`);
});

test('a label keeps clear of its own direction line', async (t) => {
  const b = board(t);
  const go = (icao, velEastMs, velNorthMs) => target({ icao, northM: icao * 20_000 - 50_000, velEastMs, velNorthMs });
  await b.accept(0, frame(1, [go(1, 250, 0), go(2, -250, 0), go(3, 0, 250), go(4, 0, -250)]));
  const slots = Object.fromEntries((await b.layout(0)).map((i) => [i.icao, i.slot]));
  assert.deepEqual(slots, { 1: 1, 2: 0, 3: 0, 4: 0 });
});

test('a label stays clear of the text above and below the scope', async (t) => {
  const b = board(t);
  const crowd = (northM, icao) => [-2, -1, 0, 1, 2].map((i) => target({ icao: icao + i, northM, eastM: i * 9000, velNorthMs: northM > 0 ? -200 : 200 }));
  await b.accept(0, frame(1, [...crowd(70_000, 10), ...crowd(-70_000, 20)]));
  const labels = (await b.layout(0)).map((i) => i.labelBox).filter((box) => box[2] > box[0]);
  assert.ok(labels.length > 3);
  assert.ok(labels.every((box) => box[1] >= 28 && box[3] <= 372), JSON.stringify(labels));
});

test('a label falls back to the registration', async (t) => {
  const b = board(t);
  await b.accept(0, frame(1, [target({ callsign: '', registration: 'D-ABCD' })]));
  assert.equal((await b.layout(0))[0].label, 'D-ABCD');
});

const listen = (server) => new Promise((resolve) => { server.listen(0, '127.0.0.1', () => resolve(server.address().port)); });

test('polls the real server over one connection and survives it restarting', async (t) => {
  const b = board(t);
  let body = frame(1, Array.from({ length: 40 }, (_, i) => target({ icao: i })));
  const state = { current: () => ({ frame: body, etag: `W/"${body.readUInt32LE(8)}"` }) };
  const start = () => createHttpServer({ state, demand() {}, health: () => ({}) });
  let server = start();
  const port = await listen(server);
  const first = await b.fetch(port);
  assert.deepEqual([first.result, first.length, first.newLink, first.valid], [0, 1784, 1, 1]);
  assert.equal((await b.fetch(port)).result, 1, 'unchanged');
  for (let i = 2; i < 300; i += 1) {
    body = frame(i, i % 3 ? [target()] : []);
    const { result, length, connects } = await b.fetch(port);
    assert.deepEqual([result, length, connects], [0, body.length, 1]);
  }
  server.close();
  server.closeAllConnections();
  assert.equal((await b.fetch(port)).error, 'server not running');
  server = start();
  await new Promise((resolve) => { server.listen(port, '127.0.0.1', resolve); });
  t.after(() => { server.close(); server.closeAllConnections(); });
  assert.deepEqual([(await b.fetch(port)).newLink, (await b.fetch(port)).result], [1, 1]);
  server.closeAllConnections();  // the server drops an idle connection; the next poll must not fail
  await new Promise((resolve) => { setTimeout(resolve, 20); });
  const again = await b.fetch(port);
  assert.deepEqual([again.result, again.newLink], [0, 1]);
});

test('odd servers give an error, never a hang or a crash', async (t) => {
  const b = board(t);
  const answers = {
    'not a scope server': ['hello\r\n\r\n', 'HTTP/1.1 200 OK\r\n\r\n', 'HTTP/1.1 200 OK\r\nContent-Length: 99999\r\n\r\n', `HTTP/1.1 200 OK\r\nX: ${'y'.repeat(2000)}`,
      'HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\ntoo much'],
    'server error': ['HTTP/1.1 500 Oops\r\nContent-Length: 0\r\n\r\n'],
    'connection lost': ['HTTP/1.1 200 OK\r\nContent-Length: 50\r\n\r\nshort', 'HTTP/1.1 200'],
  };
  for (const [error, replies] of Object.entries(answers)) {
    for (const reply of replies) {
      const server = createServer((socket) => { socket.on('error', () => {}); socket.once('data', () => socket.end(reply)); });
      const port = await listen(server);
      assert.equal((await b.fetch(port)).error, error, reply.slice(0, 50));
      server.close();
    }
  }
  const silent = createServer((socket) => { socket.on('error', () => {}); });
  const port = await listen(silent);
  const start = performance.now();
  assert.equal((await b.fetch(port)).error, 'server not answering');
  assert.ok(performance.now() - start < 4000);
  silent.close();
});

test('details share the connection, and a missing aircraft does not break it', async (t) => {
  const b = board(t);
  const body = frame(1, [target()]);
  const detail = { icao24: '000001', callsign: 'route":x', operator: 'Egypt Air, "route"'.replaceAll('"', ''), route: 'CAI-LHR', distance_nm: 12.3, altitude_ft: null, squawk: '0042' };
  detail.callsign = 'MSR986';
  const state = { current: () => ({ frame: body, etag: 'W/"1"' }), flight: (icao) => (icao === 1 ? detail : null) };
  const server = createHttpServer({ state, demand() {}, health: () => ({}) });
  const port = await listen(server);
  t.after(() => { server.close(); server.closeAllConnections(); });
  assert.equal((await b.fetch(port)).result, 0);
  assert.equal((await b.fetch(port, '/flight/000001')).result, 0);
  const read = (key) => b.ask(`json ${key}`);
  assert.deepEqual([await read('route'), await read('operator'), await read('distance_nm'), await read('altitude_ft'), await read('squawk'), await read('nope'), await read('rout')],
    ['CAI-LHR', 'Egypt Air, route', '12.3', '', '0042', null, null]);
  assert.equal((await b.fetch(port, '/flight/000002')).result, 2);
  const last = await b.fetch(port);
  assert.deepEqual([last.result, last.connects], [1, 1], 'still the first connection, and the ETag still holds');
});

test('picking and stepping through aircraft', async (t) => {
  const b = board(t);
  // 40 NM over 168 px: 441 m to a pixel. Sorted by distance, the last one outside the circle.
  await b.accept(0, frame(1, [target({ icao: 11, northM: 4410 }), target({ icao: 12, eastM: 22_050 }), target({ icao: 13, northM: -44_100 }), target({ icao: 14, northM: 100_000 })]));
  const pick = (x, y) => b.ask(`pick ${x} ${y}`);
  assert.deepEqual([await pick(184, 190), await pick(234, 215), await pick(234, 222), await pick(10, 10), await pick(207, 194)], [11, 12, 0, 0, 0]);
  const step = (icao, way, all = 0) => b.ask(`step ${icao} ${way} ${all}`);
  assert.deepEqual([await step(0, 1), await step(0, -1), await step(11, 1), await step(12, 1), await step(13, 1), await step(13, 1, 1), await step(14, 1, 1), await step(12, -1), await step(11, -1), await step(999, 1)],
    [11, 11, 12, 13, 13, 14, 14, 11, 11, 11]);
  assert.equal(await b.ask('select 12'), 119);
  assert.equal(await b.ask('select 77'), -1);
});

test('gestures', async (t) => {
  const b = board(t);
  const TAP = 1, SLIDE = 2, UP = 3, DOWN = 4;
  // A finger moving from one point to another, sampled every 20 ms, then lifted.
  const drag = (x1, y1, x2, y2, ms, { gapAt = -1 } = {}) => {
    const samples = [];
    for (let at = 0; at <= ms; at += 20) {
      const f = ms ? at / ms : 0;
      samples.push(at === gapAt ? `${at},-1,-1` : `${at},${Math.round(x1 + (x2 - x1) * f)},${Math.round(y1 + (y2 - y1) * f)}`);
    }
    for (let at = ms + 20; at <= ms + 120; at += 20) samples.push(`${at},-1,-1`);
    return b.ask(`touch ${samples.join(' ')}`);
  };
  const types = async (...args) => (await drag(...args)).map(([type]) => type);
  assert.deepEqual(await drag(100, 200, 103, 204, 80), [[TAP, 100, 200]]);
  assert.deepEqual(await drag(100, 200, 100, 200, 80, { gapAt: 40 }), [[TAP, 100, 200]], 'a missed sample does not make two taps');
  assert.deepEqual(await types(100, 200, 100, 200, 1500), [], 'resting a finger does nothing');
  for (const [from, to] of [[300, 100], [60, 260]]) {
    const slides = await drag(from, 200, to, 215, 400);
    assert.ok(slides.length > 10 && slides.every(([type]) => type === SLIDE));
    const total = slides.reduce((sum, [, dx]) => sum + dx, 0);
    assert.ok(Math.abs(total) > 160 && Math.abs(total) <= 200 && Math.sign(total) === Math.sign(to - from), `${total}`);
  }
  assert.deepEqual(await types(180, 300, 185, 195, 300), [UP, UP, UP]);
  assert.deepEqual(await types(180, 100, 170, 165, 200), [DOWN, DOWN]);
  assert.deepEqual(await types(180, 100, 198, 100, 200), [], 'a small slip is neither tap nor slide');
});

test('button presses', async (t) => {
  const b = board(t);
  const press = (ms, held) => b.ask(`button 0,0 ${Array.from({ length: 80 }, (_, i) => `${20 + i * 20},${Number(i * 20 >= ms && i * 20 < ms + held)}`).join(' ')}`);
  assert.deepEqual([await press(100, 200), await press(100, 1200), await press(100, 20), await press(100, 700)], [[1], [2], [], [1]]);
});

test('zooming follows the finger', async (t) => {
  const b = board(t);
  const zoom = (start, ...pixels) => b.ask(`zoom ${start} ${pixels.join(' ')}`);
  assert.deepEqual(await zoom(40, -80, 80, 80), [80, 40, 20]);
  const slow = await zoom(10, ...Array(80).fill(-1));
  assert.deepEqual([slow.at(-1), Math.max(...slow.map((v, i) => v - (slow[i - 1] ?? 10)))], [20, 1], 'one at a time');
  assert.deepEqual(await zoom(40, -9999, 9999), [160, 5]);
});

test('the picture follows the board, but not every wobble', async (t) => {
  const b = board(t);
  const hold = (from, ms, x, y) => Array.from({ length: ms / 200 }, (_, i) => `${from + i * 200},${x},${y}`).join(' ');
  const [TOP, LEFT, BOTTOM, RIGHT] = [0, 1, 2, 3];
  // Each reading is how far the top edge and the right edge point up.
  const turns = await b.ask(`tilt ${hold(0, 1000, 660, 88)} ${hold(1000, 1000, 50, 550)} ${hold(2000, 1000, -990, 40)} ${hold(3000, 1000, 100, -800)} ${hold(4000, 1000, 700, 0)}`);
  assert.deepEqual(turns.map(([, o]) => o), [RIGHT, BOTTOM, LEFT, TOP]);
  assert.ok(turns.every(([ms], i) => ms - (i + 1) * 1000 === 400));
  assert.deepEqual(await b.ask(`tilt ${hold(0, 1000, 0, 1000)} ${hold(1000, 2000, 30, -20)}`), [[400, RIGHT]], 'flat on the table keeps the last one');
  assert.deepEqual(await b.ask(`tilt ${hold(0, 200, 0, 1000)} ${hold(200, 1000, 900, 0)} ${hold(1200, 2000, 700, 700)}`), [], 'a knock or a diagonal changes nothing');
});

test('turned pixels land where touches say they are', async (t) => {
  const b = board(t);
  for (const o of [0, 1, 2, 3]) {
    const [w, h] = o % 2 ? [448, 368] : [368, 448];
    for (const rect of [[0, 0, 16, 16], [w - 16, h - 16, 16, 16], [0, h - 16, w, 16], [32, 48, 96, 16]]) {
      assert.equal((await b.ask(`turn ${o} ${rect.join(' ')}`))[4], 1, `${o}: ${rect}`);
    }
  }
});

test('alerts are raised once, in order of importance, and stay until seen', async (t) => {
  const b = board(t);
  let sequence = 0;
  const show = (ms, ...targets) => b.accept(ms, frame(sequence += 1, targets));
  const check = (ms, on = '1111', fresh = 1) => b.ask(`alert ${ms} ${on} ${fresh}`);
  const ack = (ms) => b.ask(`alert ${ms} ack`);
  const sos = (squawk) => target({ icao: 7, callsign: 'SOS1', squawk, flags: { emergency: true } });
  const friend = target({ icao: 8, callsign: 'FRIEND', flags: { watchlist: true } });

  await show(0, friend);
  assert.deepEqual(await check(0, '1011'), [0, '', ''], 'switched off');
  assert.deepEqual(await check(0), [1, 'WATCHLIST', 'FRIEND']);
  assert.deepEqual(await check(100), [0, 'WATCHLIST', 'FRIEND'], 'raised once only');
  await show(1000, friend, sos(7700));
  assert.deepEqual(await check(1000, '1111', 0), [0, 'WATCHLIST', 'FRIEND'], 'an old feed raises nothing');
  assert.deepEqual(await check(1000), [1, 'EMERGENCY', 'SOS1'], 'the emergency takes over');
  await show(2000, friend);
  assert.deepEqual(await check(2000), [0, 'EMERGENCY', 'SOS1'], 'and stays although the aircraft is gone');
  await ack(2100);
  assert.deepEqual(await check(2200), [1, 'WATCHLIST', 'FRIEND'], 'the other one was never seen');
  await ack(2300);
  await show(3000, friend, sos(7700));
  assert.deepEqual(await check(3000), [0, '', ''], 'both have been seen');
  await show(4000, friend, sos(7600));
  assert.deepEqual(await check(4000), [1, 'RADIO LOST', 'SOS1'], 'a different code is news');
  await ack(4100);
  await show(700_000, sos(7600));
  assert.deepEqual(await check(700_000), [1, 'RADIO LOST', 'SOS1'], 'so is the same one after ten minutes away');
  await ack(700_100);
  await show(701_000, target({ icao: 9, callsign: 'DIVE', flags: { rapidDescent: true } }));
  assert.deepEqual(await check(701_000), [1, 'FAST DESCENT', 'DIVE']);
  await show(702_000, target({ icao: 9, callsign: 'DIVE' }));
  assert.deepEqual(await check(702_000), [0, '', ''], 'lesser alerts end by themselves');
});
