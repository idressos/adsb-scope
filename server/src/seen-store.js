// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

// Every ICAO address ever seen, one hex line each, append-only. A torn final line after a
// power cut is ignored on load.
import { closeSync, mkdirSync, openSync, readFileSync, writeSync } from 'node:fs';
import { dirname } from 'node:path';

export class SeenStore {
  #seen = new Set();
  #fd;

  constructor(path) {
    mkdirSync(dirname(path), { recursive: true });
    let text = '';
    try {
      text = readFileSync(path, 'latin1');
    } catch (err) {
      if (err.code !== 'ENOENT') throw err;
    }
    for (const line of text.split('\n')) if (/^[0-9a-f]{6}$/.test(line)) this.#seen.add(parseInt(line, 16));
    this.#fd = openSync(path, 'a');
    if (text && !text.endsWith('\n')) writeSync(this.#fd, '\n');
  }

  // True if this is the first time ever.
  add(icao) {
    if (this.#seen.has(icao)) return false;
    this.#seen.add(icao);
    writeSync(this.#fd, `${icao.toString(16).padStart(6, '0')}\n`);
    return true;
  }

  close() {
    closeSync(this.#fd);
  }
}
