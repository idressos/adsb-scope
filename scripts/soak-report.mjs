#!/usr/bin/env node
// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0
//
// Sum up what the board has reported. Usage: soak-report.mjs [--since 2026-01-31T12:00] [file]
import { existsSync, readFileSync } from 'node:fs';
import { parseArgs } from 'node:util';

const { values: { since = '' }, positionals } = parseArgs({ options: { since: { type: 'string' } }, allowPositionals: true });
const path = positionals[0] ?? new URL('../server/data/board.csv', import.meta.url).pathname;
const read = (file) => (existsSync(file) ? readFileSync(file, 'utf8').trim().split('\n') : []);
const rows = [...read(`${path}.old`), ...read(path)];
const names = (rows[0] ?? '').split(',');
const all = rows.filter((row) => !row.startsWith('time')).map((row) => Object.fromEntries(row.split(',')
  .map((value, i) => [names[i], i ? Number(value) : value]))).filter((row) => row.time >= since);
if (all.length < 2) {
  console.log('nothing to report yet');
  process.exit(1);
}

const first = all[0];
const last = all.at(-1);
const seconds = (a, b) => (Date.parse(`${b.time}Z`) - Date.parse(`${a.time}Z`)) / 1000;
const hours = seconds(first, last) / 3600;
const starts = all.filter((row, i) => i && row.boots !== all[i - 1].boots);
const gaps = all.map((row, i) => (i ? seconds(all[i - 1], row) : 0)).filter((gap) => gap > 150);

// Memory: the lowest reading of each full hour since the last start, first against last, and
// the slope of a line through all of them.
const run = all.slice(all.findLastIndex((row, i) => i === 0 || row.boots !== all[i - 1].boots));
const lows = Object.values(Object.groupBy(run, (row) => Math.floor(seconds(run[0], row) / 3600))).map((hour) => Math.min(...hour.map((row) => row.heap)));
if (lows.length > 1) lows.pop();
const mean = (list) => list.reduce((sum, v) => sum + v, 0) / list.length;
const mx = (lows.length - 1) / 2;
const my = mean(lows);
const slope = lows.length > 1 ? lows.reduce((sum, v, i) => sum + (i - mx) * (v - my), 0) / lows.reduce((sum, _, i) => sum + (i - mx) ** 2, 0) : 0;
const most = (name) => Math.max(...all.map((row) => row[name]));
const least = (name) => Math.min(...all.map((row) => row[name]));

const table = [
  ['From', `${first.time}Z`],
  ['To', `${last.time}Z (${(hours / 24).toFixed(2)} days)`],
  ['Restarts', starts.length ? starts.map((row) => `${row.time}Z`).join(', ') : 'none'],
  ['Crashes', last.crashes - first.crashes],
  ['Restarts by the health monitor', last.restarts - first.restarts],
  ['Longest run', `${(most('up_s') / 86400).toFixed(2)} days`],
  ['Memory, first and last full hour', `${lows[0]} and ${lows.at(-1)} bytes (${lows.at(-1) - lows[0]})`],
  ['Memory trend', `${slope.toFixed(1)} bytes an hour`],
  ['Lowest memory ever', `${least('heap_low')} bytes`],
  ['Smallest largest block', `${least('block')} bytes`],
  ['Allocations by our own tasks', most('own_alloc')],
  ['Least stack to spare', `${least('stack')} bytes`],
  ['Drawing time p50, typical', `${(mean(all.map((row) => row.p50_us)) / 1000).toFixed(1)} ms`],
  ['Drawing time p99, worst', `${(most('p99_us') / 1000).toFixed(1)} ms`],
  ['Drawing time, longest frame', `${(most('max_us') / 1000).toFixed(1)} ms`],
  ['Late frames in the last run', last.late],
  ['Link lost and made again, last run', last.reconnects],
  ['Failed polls in the last run', `${last.failures} of ${last.polls}`],
  ['Silences over 2.5 minutes', gaps.length ? `${gaps.length}, longest ${Math.round(Math.max(...gaps) / 60)} min` : 'none'],
  ['Chip temperature', `${least('temp_c')} to ${most('temp_c')} °C`],
];
console.log('| | |\n|---|---|');
for (const [name, value] of table) console.log(`| ${name} | ${value} |`);
