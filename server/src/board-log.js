// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

// Keeps what the board reports about itself once a minute, for the endurance test and for
// looking back when something went wrong. Two files of at most 5 MB: about two months.
import { appendFileSync, existsSync, mkdirSync, renameSync, statSync } from 'node:fs';
import { dirname } from 'node:path';

export const COLUMNS = ['boots', 'up_s', 'heap', 'heap_low', 'block', 'stack', 'own_alloc', 'p50_us', 'p99_us', 'max_us', 'late',
  'polls', 'failures', 'reconnects', 'crashes', 'restarts', 'temp_c'];
const HEADER = `time,${COLUMNS.join(',')}\n`;

export class BoardLog {
  #path;
  #maxBytes;
  #wall;
  latest = null;

  constructor(path, { maxBytes = 5e6, wall = () => Date.now() } = {}) {
    this.#path = path;
    this.#maxBytes = maxBytes;
    this.#wall = wall;
    mkdirSync(dirname(path), { recursive: true });
  }

  // False if the report is not one.
  add(params) {
    const values = COLUMNS.map((name) => params.get(name) ?? '');
    if (values.some((value) => !/^-?\d{0,12}$/.test(value)) || !values[0] || !values[1]) return false;
    const time = new Date(this.#wall()).toISOString().slice(0, 19);
    try {
      if (existsSync(this.#path) && statSync(this.#path).size > this.#maxBytes) renameSync(this.#path, `${this.#path}.old`);
      if (!existsSync(this.#path)) appendFileSync(this.#path, HEADER);
      appendFileSync(this.#path, `${time},${values.join(',')}\n`);
    } catch (err) {
      console.log(`cannot write ${this.#path}: ${err.message}`);  // a full disk is no reason to stop
    }
    this.latest = { time, ...Object.fromEntries(COLUMNS.map((name, i) => [name, values[i] === '' ? null : Number(values[i])])) };
    return true;
  }
}
