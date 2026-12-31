// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

// Puts the pictures of several sources together: your own receiver for what it hears, an
// online source for the rest. Where both know an aircraft, the fresher report wins and the
// other fills in what it leaves out.
const KEEP_MS = 60_000;

export class Combiner {
  #latest = new Map();
  #onFeed;

  constructor(onFeed) {
    this.#onFeed = onFeed;
  }

  // `name` is the kind of source, "receiver" or "online". Hands on the combined picture and,
  // separately, what has just arrived: only that is news about an aircraft's behaviour.
  add(name, feed, now) {
    this.#latest.set(name, { feed, at: now });
    this.#onFeed(this.combined(now), feed);
  }

  combined(now) {
    const merged = new Map();
    let newest = 0;
    for (const { feed, at } of this.#latest.values()) {
      const dataAgeS = (now - at) / 1000;
      if (now - at > KEEP_MS) continue;
      newest = Math.max(newest, feed.now);
      for (const a of feed.aircraft) {
        const own = { ...a, positionAgeS: a.positionAgeS + dataAgeS, dataAgeS };
        const other = merged.get(a.icao);
        merged.set(a.icao, other ? fill(...(own.positionAgeS <= other.positionAgeS ? [own, other] : [other, own])) : own);
      }
    }
    return { now: newest, aircraft: [...merged.values()] };
  }

  // How many aircraft each source knows, and how many only it knows.
  counts(now) {
    const known = [...this.#latest].filter(([, { at }]) => now - at <= KEEP_MS)
      .map(([name, { feed }]) => [name, new Set(feed.aircraft.map((a) => a.icao))]);
    return Object.fromEntries(known.map(([name, own]) => [name, {
      aircraft: own.size,
      only_here: [...own].filter((icao) => known.every(([other, set]) => other === name || !set.has(icao))).length,
    }]));
  }
}

const missing = (value) => value === null || value === '' || value === undefined;

function fill(best, other) {
  const result = { ...best };
  for (const [key, value] of Object.entries(other)) if (missing(result[key]) && !missing(value)) result[key] = value;
  // An aircraft on the ground has no altitude, and must not be given an old one.
  if (best.onGround) result.altitudeFt = best.altitudeFt;
  return result;
}
