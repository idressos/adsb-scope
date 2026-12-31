// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

// Registration, type, owner and military flag by ICAO address, from tar1090-db's
// aircraft.csv.gz (the Mictronics database). About 650,000 rows, so the text stays in one
// buffer with a sorted index over it instead of becoming that many objects.
import { readFile } from 'node:fs/promises';
import { promisify } from 'node:util';
import { gunzip } from 'node:zlib';

const NEWLINE = 10;

export class AircraftDb {
  #text;
  #keys;
  #offsets;

  constructor(csv) {
    const rows = [];
    for (let start = 0; start < csv.length;) {
      let end = csv.indexOf(NEWLINE, start);
      if (end === -1) end = csv.length;
      const hex = csv.toString('latin1', start, start + 7);
      if (/^[0-9A-Fa-f]{6};$/.test(hex)) rows.push([parseInt(hex, 16), start]);
      start = end + 1;
    }
    rows.sort((a, b) => a[0] - b[0]);
    this.#text = csv;
    this.#keys = Uint32Array.from(rows, (row) => row[0]);
    this.#offsets = Uint32Array.from(rows, (row) => row[1]);
  }

  static async load(path) {
    return new AircraftDb(await promisify(gunzip)(await readFile(path)));
  }

  get size() {
    return this.#keys.length;
  }

  lookup(icao) {
    let low = 0;
    let high = this.#keys.length - 1;
    while (low <= high) {
      const mid = (low + high) >> 1;
      if (this.#keys[mid] === icao) return this.#parse(this.#offsets[mid]);
      if (this.#keys[mid] < icao) low = mid + 1;
      else high = mid - 1;
    }
    return null;
  }

  #parse(start) {
    let end = this.#text.indexOf(NEWLINE, start);
    if (end === -1) end = this.#text.length;
    const [, registration, type, flags = '', typeName = '', , operator = ''] = this.#text.toString('utf8', start, end).split(';');
    return { registration, type, military: flags[0] === '1', typeName, operator };
  }
}
