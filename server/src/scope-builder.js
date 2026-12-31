// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

// Turns a feed into the list of targets for one frame.
import { airlineCode } from './airlines.js';
import { KT_MS, NM_M, advance, distanceBearing, project, projectVelocity } from './geo.js';
import { Behaviour } from './behaviour.js';
import { MAX_TARGETS, NON_ICAO } from './protocol.js';

const MAX_POSITION_AGE_S = 60;
const FORGET_AFTER_MS = 10 * 60_000;
const EMERGENCY_CODES = new Set([7500, 7600, 7700]);
// One corrupted reply, or a pilot dialling past 7700, must not raise an alarm.
const EMERGENCY_HOLD_MS = 4000;
// Nor must a code from a source that has gone quiet while another carries on.
const EMERGENCY_DATA_AGE_S = 15;

export class ScopeBuilder {
  #db;
  #seen;
  #airlines = new Map();
  #routes;
  #tracks = new Map();

  constructor({ db = null, seen = null, routes = null } = {}) {
    this.#db = db;
    this.#seen = seen;
    this.#routes = routes;
  }

  setDb(db) {
    this.#db = db;
  }

  setAirlines(airlines) {
    this.#airlines = airlines;
  }

  // Everything known about one aircraft, for the detail strip. Null if it is not in the feed.
  // The owner's name is left out on purpose: for private aircraft it is a person.
  detail(feed, icao, feedAgeS, config) {
    const a = feed.aircraft.find((entry) => entry.icao === icao);
    if (!a || a.positionAgeS + feedAgeS > MAX_POSITION_AGE_S) return null;
    const moving = a.speedKt !== null && a.track !== null;
    const at = moving ? advance(a.lat, a.lon, a.speedKt * KT_MS, a.track, a.positionAgeS + feedAgeS) : a;
    const { distance, bearing } = distanceBearing(config.home, at.lat, at.lon);
    const known = a.icao & NON_ICAO ? null : this.#db?.lookup(a.icao);
    return {
      icao24: hexAddress(icao),
      callsign: a.callsign,
      registration: a.registration || known?.registration || '',
      type: a.type || known?.type || '',
      type_name: known?.typeName ?? '',
      operator: this.#airlines.get(airlineCode(a.callsign)) ?? '',
      route: this.#routes?.get(a.callsign) ?? '',
      distance_nm: Math.round((distance / NM_M) * 10) / 10,
      bearing_deg: Math.round(bearing) % 360,
      speed_kt: a.speedKt === null ? null : Math.round(a.speedKt),
      altitude_ft: a.altitudeFt,
      vertical_rate_fpm: a.verticalRateFpm,
      squawk: a.squawk === null ? '' : String(a.squawk).padStart(4, '0'),
    };
  }

  // Record per-aircraft history. Once per feed, not once per frame.
  observe(feed, now) {
    for (const a of feed.aircraft) {
      let track = this.#tracks.get(a.icao);
      if (!track) {
        const real = (a.icao & NON_ICAO) === 0;
        track = { firstSighting: real && (this.#seen?.add(a.icao) ?? false), squawk: null, squawkSince: now, squawkUpdates: 0, behaviour: new Behaviour() };
        this.#tracks.set(a.icao, track);
      }
      track.lastSeen = now;
      if (a.squawk !== track.squawk) Object.assign(track, { squawk: a.squawk, squawkSince: now, squawkUpdates: 0 });
      track.squawkUpdates += 1;
      track.squawkHeldMs = now - track.squawkSince;
      track.behaviour.update(a, now);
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
    // The airline flying it and the registered owner are often different companies; match either.
    const operator = [this.#airlines.get(airlineCode(a.callsign)), a.operator || known?.operator].filter(Boolean).join(' / ');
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
          && (a.dataAgeS ?? 0) < EMERGENCY_DATA_AGE_S && track.squawkUpdates >= 2 && track.squawkHeldMs >= EMERGENCY_HOLD_MS,
        military: a.military ?? known?.military ?? false,
        firstSighting: track?.firstSighting ?? false,
        rapidDescent: track?.behaviour.rapidDescent ?? false,
        orbiting: track?.behaviour.orbiting ?? false,
      },
    };
  }
}

export const hexAddress = (icao) => (icao & NON_ICAO ? '~' : '') + (icao & 0xffffff).toString(16).padStart(6, '0');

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
