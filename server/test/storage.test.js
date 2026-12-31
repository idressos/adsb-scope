// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import { appendFileSync, mkdtempSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import test from 'node:test';
import { AircraftDb } from '../src/aircraft-db.js';
import { SeenStore } from '../src/seen-store.js';

test('aircraft database lookup', () => {
  const db = new AircraftDb(Buffer.from('A65424;N507CA;CRJ2;00;BOMBARDIER;;SOMEONE;\n000001;;;10;;;Miscode;\n4CA7B5;EI-ABC;B738;00;BOEING;2008;RYANAIR;'));
  assert.equal(db.size, 3);
  assert.deepEqual(db.lookup(0x4ca7b5), { registration: 'EI-ABC', type: 'B738', military: false, typeName: 'BOEING', operator: 'RYANAIR' });
  assert.equal(db.lookup(1).military, true);
  assert.equal(db.lookup(2), null);
});

test('first sightings survive a restart and a torn write', (t) => {
  const dir = mkdtempSync(join(tmpdir(), 'seen-'));
  t.after(() => rmSync(dir, { recursive: true }));
  const path = join(dir, 'deep', 'seen.txt');
  const a = new SeenStore(path);
  assert.deepEqual([a.add(0xabc), a.add(0xabc)], [true, false]);
  a.close();
  appendFileSync(path, '12');
  const b = new SeenStore(path);
  assert.deepEqual([b.add(0xabc), b.add(0xdef)], [false, true]);
  b.close();
  const c = new SeenStore(path);
  assert.equal(c.add(0xdef), false);
  c.close();
});
