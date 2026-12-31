// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

// Picks which source feeds the scope. Sources are in order of preference; the first one
// that is not down is active. The receiver on the LAN is polled all the time, so its
// recovery is noticed. Online sources are polled only while active and only while a board
// is asking, so an unplugged board costs the provider nothing.
const DEMAND_MS = 90_000;  // longer than the slowest a board may poll
const STALLED_MS = 10_000;
const RECOVERY_POLLS = 10;
const MAX_BACKOFF_MS = 60_000;

export class SourceManager {
  #states;
  #onFeed;
  #now;
  #wall;
  #demandAt = -Infinity;
  #active = null;
  #lastSwitch = null;

  constructor(sources, onFeed, { now = () => performance.now(), wall = () => Date.now() } = {}) {
    this.#onFeed = onFeed;
    this.#now = now;
    this.#wall = wall;
    this.#states = sources.map((source) => ({
      source, down: false, downUntil: 0, errors: 0, goodRun: 0, nextPollAt: 0, inFlight: false,
      lastError: null, feedNow: null, feedAdvancedAt: now(), requests: 0,
    }));
    this.#choose('startup');
  }

  demand() {
    this.#demandAt = this.#now();
  }

  // Call often. Returns when the polls it started have finished, which only tests wait for.
  async step() {
    const now = this.#now();
    for (const state of this.#states) {
      if (state.down && state.source.onDemand && now >= state.downUntil) {
        state.down = false;
        state.errors = state.source.failAfter - 1;  // one more failure puts it straight back
        this.#choose(`${state.source.name} due for another try`);
      }
    }
    const wanted = now - this.#demandAt < DEMAND_MS;
    await Promise.all(this.#states
      .filter((s) => !s.inFlight && now >= s.nextPollAt && (!s.source.onDemand || (s === this.#active && wanted)))
      .map((s) => this.#poll(s)));
  }

  status() {
    return {
      active: this.#active?.source.name ?? null,
      credit: this.#active?.source.credit ?? null,
      last_switch: this.#lastSwitch,
      sources: this.#states.map((s) => ({
        name: s.source.name, down: s.down, consecutive_errors: s.errors, last_error: s.lastError, requests: s.requests,
      })),
    };
  }

  async #poll(state) {
    const { source } = state;
    state.inFlight = true;
    state.nextPollAt = this.#now() + source.pollMs;
    try {
      const feed = await source.poll();
      if (feed) {
        state.requests += 1;
        this.#received(state, feed);
      }
    } catch (err) {
      state.requests += 1;
      this.#failed(state, err);
    } finally {
      state.inFlight = false;
    }
  }

  #received(state, feed) {
    const now = this.#now();
    // A receiver whose decoder died keeps serving its last file with HTTP 200.
    if (feed.now === state.feedNow) {
      if (now - state.feedAdvancedAt > STALLED_MS) this.#failed(state, new Error('feed has stopped updating'));
      return;
    }
    state.feedNow = feed.now;
    state.feedAdvancedAt = now;
    state.errors = 0;
    state.lastError = null;
    state.goodRun += 1;
    // The wait stops flapping between sources. With nothing else working there is no reason to.
    if (state.down && (state.goodRun >= RECOVERY_POLLS || !this.#active)) {
      state.down = false;
      this.#choose(`${state.source.name} recovered`);
    }
    if (state === this.#active) this.#onFeed(feed, now);
  }

  #failed(state, err) {
    const { source } = state;
    state.errors += 1;
    state.goodRun = 0;
    state.lastError = err.message;
    if (source.onDemand) {
      const backoff = Math.min(MAX_BACKOFF_MS, source.pollMs * 2 ** state.errors);
      state.nextPollAt = this.#now() + backoff;
    }
    if (err.limited || state.errors >= source.failAfter) {
      state.down = true;
      state.downUntil = this.#now() + Math.max(source.cooloffS, err.retryAfterS ?? 0) * 1000;
      this.#choose(`${source.name}: ${err.message}`);
    }
  }

  #choose(reason) {
    const next = this.#states.find((s) => !s.down) ?? null;
    if (next === this.#active) return;
    this.#lastSwitch = {
      from: this.#active?.source.name ?? null,
      to: next?.source.name ?? null,
      reason,
      at: new Date(this.#wall()).toISOString(),
    };
    this.#active = next;
    if (next) next.feedAdvancedAt = this.#now();
  }
}
