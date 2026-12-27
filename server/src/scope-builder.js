// Turns a feed into the list of targets for one frame.
import { KT_MS, NM_M, advance, project, projectVelocity } from './geo.js';
import { MAX_TARGETS, NON_ICAO } from './protocol.js';

const MAX_POSITION_AGE_S = 60;
const FORGET_AFTER_MS = 10 * 60_000;
const EMERGENCY_CODES = new Set([7500, 7600, 7700]);
// One corrupted reply, or a pilot dialling past 7700, must not raise an alarm.
const EMERGENCY_HOLD_MS = 4000;

export class ScopeBuilder {
  #db;
  #seen;
  #tracks = new Map();

  constructor({ db = null, seen = null } = {}) {
    this.#db = db;
    this.#seen = seen;
  }

  setDb(db) {
    this.#db = db;
  }

  // Record per-aircraft history. Once per feed, not once per frame.
  observe(feed, now) {
    for (const a of feed.aircraft) {
      let track = this.#tracks.get(a.icao);
      if (!track) {
        const real = (a.icao & NON_ICAO) === 0;
        track = { firstSighting: real && (this.#seen?.add(a.icao) ?? false), squawk: null, squawkSince: now, squawkUpdates: 0 };
        this.#tracks.set(a.icao, track);
      }
      track.lastSeen = now;
      if (a.squawk !== track.squawk) Object.assign(track, { squawk: a.squawk, squawkSince: now, squawkUpdates: 0 });
      track.squawkUpdates += 1;
      track.squawkHeldMs = now - track.squawkSince;
    }
    for (const [icao, track] of this.#tracks) if (now - track.lastSeen > FORGET_AFTER_MS) this.#tracks.delete(icao);
  }

  build(feed, feedAgeS, config) {
    const radiusM = config.radius_nm * NM_M;
    const inRange = [];
    for (const a of feed.aircraft) {
      const ageS = a.positionAgeS + feedAgeS;
      if (ageS > MAX_POSITION_AGE_S || (a.onGround && !config.show_ground)) continue;
      const moving = a.speedKt !== null && a.track !== null;
      const speed = moving ? a.speedKt * KT_MS : 0;
      const at = moving ? advance(a.lat, a.lon, speed, a.track, ageS) : a;
      const { north, east, distance } = project(config.home, at.lat, at.lon);
      if (distance > radiusM) continue;
      const velocity = moving ? projectVelocity(config.home, at.lat, at.lon, speed, a.track) : { north: 0, east: 0 };
      inRange.push(this.#target(a, { north, east, distance, velocity, ageS }, config));
    }
    const byDistance = (a, b) => a.distance - b.distance;
    const important = (t) => t.flags.emergency || t.flags.watchlist;
    const targets = inRange
      .sort((a, b) => important(b) - important(a) || byDistance(a, b))
      .slice(0, MAX_TARGETS)
      .sort(byDistance);
    return { targets, total: inRange.length };
  }

  #target(a, { north, east, distance, velocity, ageS }, config) {
    const known = a.icao & NON_ICAO ? null : this.#db?.lookup(a.icao);
    const track = this.#tracks.get(a.icao);
    const registration = a.registration || known?.registration || '';
    const type = a.type || known?.type || '';
    const operator = a.operator || known?.operator || '';
    return {
      icao: a.icao,
      distance,
      northM: north,
      eastM: east,
      velNorthMs: velocity.north,
      velEastMs: velocity.east,
      altitudeFt: a.altitudeFt,
      verticalRateFpm: a.verticalRateFpm,
      squawk: a.squawk,
      headingDeg: a.headingDeg,
      category: a.category,
      palette: paletteIndex(a, config.altitude_palette ?? []),
      callsign: a.callsign,
      registration,
      type,
      ageS,
      flags: {
        onGround: a.onGround,
        watchlist: onWatchlist({ icao: a.icao, registration, type, operator }, config.watchlists),
        emergency: EMERGENCY_CODES.has(a.squawk) && track?.squawk === a.squawk
          && track.squawkUpdates >= 2 && track.squawkHeldMs >= EMERGENCY_HOLD_MS,
        military: a.military ?? known?.military ?? false,
        firstSighting: track?.firstSighting ?? false,
      },
    };
  }
}

export function paletteIndex({ onGround, altitudeFt }, bands) {
  if (onGround) return 1;
  if (altitudeFt === null) return 0;
  return bands.find((band) => band.below_ft === undefined || altitudeFt < band.below_ft)?.index ?? 0;
}

export function onWatchlist({ icao, registration, type, operator }, lists = {}) {
  const has = (list, value) => value !== '' && (list ?? []).some((entry) => entry.toUpperCase() === value.toUpperCase());
  return has(lists.registrations, registration)
    || has(lists.types, type)
    || (lists.operators ?? []).some((entry) => operator.toUpperCase().includes(entry.toUpperCase()))
    || ((icao & NON_ICAO) === 0
      && (lists.hex_ranges ?? []).some(([from, to]) => icao >= parseInt(from, 16) && icao <= parseInt(to, 16)));
}
