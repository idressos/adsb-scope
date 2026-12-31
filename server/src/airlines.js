// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

// Airline names by the three-letter prefix of a callsign, from tar1090-db's operators.js.
import { readFile } from 'node:fs/promises';
import { promisify } from 'node:util';
import { gunzip } from 'node:zlib';

export async function loadAirlines(path) {
  const entries = JSON.parse(await promisify(gunzip)(await readFile(path)));
  return new Map(Object.entries(entries).map(([code, { n: name }]) => [code, name]));
}

// Airline flights are three letters and then a digit. A private aircraft flies under its
// registration instead, and must not be mistaken for an airline.
export const airlineCode = (callsign) => /^([A-Z]{3})\d[A-Z0-9]*$/.exec(callsign)?.[1] ?? null;
