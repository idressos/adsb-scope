// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { existsSync, mkdtempSync, readFileSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import test from 'node:test';
import { BoardLog, COLUMNS } from '../src/board-log.js';

const report = (over = {}) => new URLSearchParams({ ...Object.fromEntries(COLUMNS.map((name) => [name, '0'])), boots: '5', up_s: '60', heap: '120000', ...over });
const setup = (t) => {
  const dir = mkdtempSync(join(tmpdir(), 'board-'));
  t.after(() => rmSync(dir, { recursive: true }));
  return join(dir, 'board.csv');
};

test('reports are kept, junk is not, and the file cannot grow for ever', (t) => {
  const path = setup(t);
  const log = new BoardLog(path, { maxBytes: 500, wall: () => 0 });
  assert.equal(log.add(new URLSearchParams()), false);
  assert.equal(log.add(report({ heap: '=cmd()' })), false);
  assert.equal(log.add(report({ temp_c: '' })), true);
  assert.deepEqual([log.latest.heap, log.latest.temp_c], [120000, null]);
  for (let i = 0; i < 50; i += 1) log.add(report());
  assert.ok(readFileSync(path).length < 700 && existsSync(`${path}.old`));
  assert.ok(readFileSync(path, 'utf8').startsWith('time,boots,'));
});

test('the summary finds a leak, a restart and a silence', (t) => {
  const path = setup(t);
  let now = Date.UTC(2026, 0, 1);
  const log = new BoardLog(path, { wall: () => now });
  const run = (minutes, boots, leak) => {
    for (let i = 0; i < minutes; i += 1, now += 60_000) log.add(report({ boots: `${boots}`, up_s: `${i * 60}`, heap: `${120000 - Math.floor((i / 60) * leak)}` }));
  };
  run(180, 5, 0);
  now += 600_000;
  run(600, 6, 100);
  const text = execFileSync(process.execPath, [new URL('../../scripts/soak-report.mjs', import.meta.url).pathname, path]).toString();
  assert.match(text, /Restarts \| 2026-01-01T03:10:00Z/);
  assert.match(text, /Memory trend \| -100\.0 bytes an hour/);
  assert.match(text, /Silences over 2\.5 minutes \| 1, longest 11 min/);
});
