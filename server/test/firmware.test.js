// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import { mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import test from 'node:test';
import { Firmware } from '../src/firmware.js';
import { createHttpServer } from '../src/http-server.js';

function image(fill, size = 5000) {
  const buf = Buffer.alloc(size, fill);
  buf[0] = 0xe9;
  buf.writeUInt32LE(0xabcd5432, 32);
  buf.fill(0, 48, 80);
  buf.write('v1.2', 48);
  return buf;
}

test('an image is offered in pieces that add up to it', async (t) => {
  const dir = mkdtempSync(join(tmpdir(), 'firmware-'));
  const path = join(dir, 'firmware.bin');
  const server = createHttpServer({ state: {}, demand() {}, health: () => ({}), firmware: new Firmware(path) });
  await new Promise((resolve) => { server.listen(0, '127.0.0.1', resolve); });
  t.after(() => { server.close(); server.closeAllConnections(); rmSync(dir, { recursive: true }); });
  const get = (what) => fetch(`http://127.0.0.1:${server.address().port}${what}`);
  const info = async () => (await get('/firmware.json')).json();

  assert.deepEqual(await info(), { id: '', version: '', size: 0 });
  writeFileSync(path, 'not firmware');
  assert.equal((await info()).id, '');

  const first = image(0x11);
  writeFileSync(path, first);
  const { id, version, size } = await info();
  assert.deepEqual([id, version, size], ['1111111111111111', 'v1.2', 5000]);
  const pieces = [];
  for (let offset = 0; offset < size;) {
    const response = await get(`/firmware.bin?id=${id}&offset=${offset}`);
    const piece = Buffer.from(await response.arrayBuffer());
    assert.equal(Number(response.headers.get('content-length')), piece.length);
    assert.ok(piece.length <= 1536);
    pieces.push(piece);
    offset += piece.length;
  }
  assert.ok(Buffer.concat(pieces).equals(first));

  for (const query of [`id=${id}&offset=5000`, `id=${id}&offset=-1`, `id=${id}&offset=x`, `id=${id}`, 'offset=0']) {
    assert.equal((await get(`/firmware.bin?${query}`)).status, 404, query);
  }
  writeFileSync(path, image(0x22, 6000));
  assert.equal((await get(`/firmware.bin?id=${id}&offset=0`)).status, 404, 'a new image must not be mixed with the old');
  assert.equal((await info()).id, '2222222222222222');
});
