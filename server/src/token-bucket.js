// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

// Holds at most one token, so a burst is impossible no matter how long it has been idle.
// `now` must be monotonic: a wall clock stepping forward would mint free requests.
export class TokenBucket {
  #intervalMs;
  #now;
  #nextAt = -Infinity;

  // `startEmpty`: wait one interval before the first token, for when an earlier process may
  // have used the last one a moment ago.
  constructor(intervalMs, now = () => performance.now(), { startEmpty = false } = {}) {
    this.#intervalMs = intervalMs;
    this.#now = now;
    if (startEmpty) this.#nextAt = now() + intervalMs;
  }

  tryTake() {
    const now = this.#now();
    if (now < this.#nextAt) return false;
    this.#nextAt = now + this.#intervalMs;
    return true;
  }
}
