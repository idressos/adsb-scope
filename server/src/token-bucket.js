// Holds at most one token, so a burst is impossible no matter how long it has been idle.
// `now` must be monotonic: a wall clock stepping forward would mint free requests.
export class TokenBucket {
  #intervalMs;
  #now;
  #nextAt = -Infinity;

  constructor(intervalMs, now = () => performance.now()) {
    this.#intervalMs = intervalMs;
    this.#now = now;
  }

  tryTake() {
    const now = this.#now();
    if (now < this.#nextAt) return false;
    this.#nextAt = now + this.#intervalMs;
    return true;
  }
}
