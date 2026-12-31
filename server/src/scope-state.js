// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

// Holds the current frame. It is rebuilt when a feed arrives, when the feed goes stale or
// recovers, and when the config changes. Requests only read it.
import { encodeFrame, frameEtag, stampFrame } from './protocol.js';

const STALE_AFTER_MS = 15_000;
const EMPTY_FEED = { now: 0, aircraft: [] };

export class ScopeState {
  #builder;
  #config;
  #now;
  #wall;
  #feed = EMPTY_FEED;
  #feedAt = -Infinity;
  #sequence;
  #stale = true;
  #frame;
  #etag;
  #total = 0;

  constructor(builder, config, { now = () => performance.now(), wall = () => Date.now() } = {}) {
    this.#builder = builder;
    this.#config = config;
    this.#now = now;
    this.#wall = wall;
    this.#sequence = Math.floor(wall() / 1000) >>> 0;
    this.#rebuild();
  }

  // `news` is the part of it that has just arrived, if the feed is put together from several.
  ingest(feed, news = feed) {
    this.#feed = feed;
    this.#feedAt = this.#now();
    this.#stale = false;
    this.#builder.observe(news, this.#feedAt);
    this.#rebuild();
  }

  setConfig(config) {
    this.#config = config;
    this.#rebuild();
  }

  // Call about once a second.
  tick() {
    const stale = this.#feedAgeMs() > STALE_AFTER_MS;
    if (stale === this.#stale) return;
    this.#stale = stale;
    this.#rebuild();
  }

  current() {
    const frame = stampFrame(Buffer.from(this.#frame), Math.floor(this.#wall() / 1000), this.#feedAgeMs());
    return { frame, etag: this.#etag };
  }

  flight(icao) {
    const age = this.#feedAgeMs();
    return Number.isFinite(age) ? this.#builder.detail(this.#feed, icao, age / 1000, this.#config) : null;
  }

  status() {
    const age = this.#feedAgeMs();
    return { stale: this.#stale, feed_age_ms: Number.isFinite(age) ? Math.round(age) : null, sequence: this.#sequence, aircraft_in_range: this.#total };
  }

  #feedAgeMs() {
    return this.#now() - this.#feedAt;
  }

  #rebuild() {
    const age = this.#feedAgeMs();
    const { targets, total } = this.#builder.build(this.#feed, Number.isFinite(age) ? age / 1000 : 0, this.#config);
    this.#sequence = (this.#sequence + 1) >>> 0;
    this.#total = total;
    this.#frame = encodeFrame({
      flags: {
        stale: this.#stale,
        emergency: targets.some((t) => t.flags.emergency),
        watchlist: targets.some((t) => t.flags.watchlist),
      },
      sequence: this.#sequence,
      serverTime: 0,
      feedAgeMs: 0,
      total,
      utcOffsetMin: utcOffsetMinutes(this.#config.timezone ?? 'UTC', this.#wall()),
      targets,
    });
    this.#etag = frameEtag(this.#frame);
  }
}

export function utcOffsetMinutes(timezone, atMs) {
  const name = new Intl.DateTimeFormat('en', { timeZone: timezone, timeZoneName: 'longOffset' })
    .formatToParts(atMs).find((part) => part.type === 'timeZoneName').value;
  const match = /GMT([+-])(\d\d):(\d\d)/.exec(name);
  return match ? (match[1] === '-' ? -1 : 1) * (Number(match[2]) * 60 + Number(match[3])) : 0;
}
