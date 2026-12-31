// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

// Routes by callsign, from adsb.lol's static files (ODbL 1.0). These are the routes on file
// for a flight number, not live flight plans, so they can be wrong.
import { airlineCode } from './airlines.js';

const BASE = 'https://vrs-standing-data.adsb.lol/routes';
const KEEP_MS = 24 * 3600_000;
const RETRY_MS = 10 * 60_000;
const MAX_ENTRIES = 500;

export class RouteLookup {
  #cache = new Map();
  #fetch;
  #now;

  constructor({ fetch = globalThis.fetch, now = () => performance.now() } = {}) {
    this.#fetch = fetch;
    this.#now = now;
  }

  // Never waits. Returns "LHR-DXB", or null if there is none or it is still being looked up.
  get(callsign) {
    if (!airlineCode(callsign)) return null;
    const known = this.#cache.get(callsign);
    if (known && this.#now() < known.until) return known.route;
    if (this.#cache.size >= MAX_ENTRIES) this.#cache.delete(this.#cache.keys().next().value);
    const entry = { route: known?.route ?? null, until: this.#now() + RETRY_MS };
    this.#cache.delete(callsign);
    this.#cache.set(callsign, entry);
    entry.done = this.#look(callsign, entry);
    return entry.route;
  }

  // For tests: resolves when the lookup in progress has finished.
  settled(callsign) {
    return this.#cache.get(callsign)?.done;
  }

  async #look(callsign, entry) {
    try {
      const response = await this.#fetch(`${BASE}/${callsign.slice(0, 2)}/${callsign}.json`, {
        headers: { 'user-agent': 'adsb-scope/0.1 (personal desk display)' }, signal: AbortSignal.timeout(5000),
      });
      if (response.status === 404) {
        await response.body?.cancel();
        Object.assign(entry, { route: null, until: this.#now() + KEEP_MS });
      } else if (response.ok) {
        const data = await response.json();
        const codes = String(data._airport_codes_iata ?? data.airport_codes ?? '');
        const route = /^[A-Z0-9]{3,4}(-[A-Z0-9]{3,4})+$/.test(codes) ? codes : null;
        Object.assign(entry, { route, until: this.#now() + KEEP_MS });
      }
    } catch {
      // Not worth failing a selection over. Tried again after RETRY_MS.
    }
  }
}
