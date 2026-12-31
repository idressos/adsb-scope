// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

import { readFile } from 'node:fs/promises';
import { normalizeFeed } from './normalize.js';
import { PROVIDERS } from './providers.js';
import { TokenBucket } from './token-bucket.js';

const TIMEOUT_MS = 8000;
const USER_AGENT = 'adsb-scope/0.1 (personal desk display)';

export class SourceError extends Error {
  constructor(message, { limited = false, retryAfterS = 0 } = {}) {
    super(message);
    this.limited = limited;
    this.retryAfterS = retryAfterS;
  }
}

export class HttpSource {
  #url;
  #headers;
  #bucket;
  #fetch;

  constructor({ name, url, headers = {}, pollMs, bucket = null, onDemand, cooloffS, failAfter, credit = null, fetch = globalThis.fetch }) {
    Object.assign(this, { name, pollMs, onDemand, cooloffS, failAfter, credit });
    this.#url = url;
    this.#headers = headers;
    this.#bucket = bucket;
    this.#fetch = fetch;
  }

  // Returns a normalized feed, or null if the rate limit says not yet. Every request to a
  // rate-limited provider goes through here, so nothing can get past the bucket.
  async poll() {
    if (this.#bucket && !this.#bucket.tryTake()) return null;
    let response;
    try {
      response = await this.#fetch(this.#url(), {
        headers: { 'user-agent': USER_AGENT, accept: 'application/json', ...this.#headers },
        signal: AbortSignal.timeout(TIMEOUT_MS),
        redirect: 'error',  // following one would be a second request the bucket never saw
      });
    } catch (err) {
      throw new SourceError(err.name === 'TimeoutError' ? 'timed out' : `unreachable: ${err.cause?.code ?? err.code ?? err.message}`);
    }
    if (!response.ok) {
      await response.body?.cancel();
      throw new SourceError(`HTTP ${response.status}`, {
        limited: response.status === 429,
        retryAfterS: Number(response.headers.get('retry-after')) || 0,
      });
    }
    try {
      return normalizeFeed(await response.json());
    } catch (err) {
      throw new SourceError(`bad response: ${err.message}`);
    }
  }
}

// A receiver on this computer: its file is read directly, with no web server in between. It
// is replaced in one step, so it is never seen half-written.
const fromFile = async (url) => new Response(await readFile(new URL(url)));

export function localSource(config, options = {}) {
  return new HttpSource({
    name: 'local',
    url: () => config.url,
    pollMs: config.poll_ms ?? 1000,
    onDemand: false,
    cooloffS: 0,
    failAfter: config.failover_after_errors ?? 5,
    ...(config.url.startsWith('file:') ? { fetch: fromFile } : {}),
    ...options,
  });
}

// The provider needs a centre, but not the exact one: round it to 0.1 degree (at most
// about 4.3 NM off) and widen the circle to match, so the home position is not disclosed.
export function queryArea(home, radiusNm) {
  return { lat: home.lat.toFixed(1), lon: home.lon.toFixed(1), nm: Math.ceil(radiusNm + 5) };
}

// One bucket per provider for the life of the process, so reloading the config or listing a
// provider twice cannot produce extra requests.
const buckets = new Map();
function sharedBucket(name) {
  if (!buckets.has(name)) buckets.set(name, new TokenBucket(PROVIDERS[name].minIntervalMs, undefined, { startEmpty: true }));
  return buckets.get(name);
}

export function onlineSource(config, area, options = {}) {
  const provider = PROVIDERS[config.provider];
  if (provider.keyRequired && !config.api_key) throw new Error(`${config.provider} needs an api_key`);
  return new HttpSource({
    name: config.provider,
    url: () => provider.url(area()),
    headers: config.api_key ? { [provider.keyHeader]: config.api_key } : {},
    pollMs: Math.max(provider.minIntervalMs, config.poll_ms ?? provider.defaultPollMs),
    bucket: sharedBucket(config.provider),
    onDemand: true,
    cooloffS: config.cooloff_s ?? 300,
    failAfter: 3,
    credit: provider.credit,
    ...options,
  });
}
