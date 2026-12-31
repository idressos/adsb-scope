// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

// The scope plane is azimuthal equidistant around home: a target's distance from the
// centre is its true great-circle distance, and its direction is its true bearing.
const EARTH_M = 6371008.8;
const RAD = Math.PI / 180;
export const NM_M = 1852;
export const KT_MS = NM_M / 3600;

export function distanceBearing(home, lat, lon) {
  const p1 = home.lat * RAD;
  const p2 = lat * RAD;
  const dl = (lon - home.lon) * RAD;
  const h = Math.sin((p2 - p1) / 2) ** 2 + Math.cos(p1) * Math.cos(p2) * Math.sin(dl / 2) ** 2;
  const distance = 2 * EARTH_M * Math.asin(Math.min(1, Math.sqrt(h)));
  const y = Math.sin(dl) * Math.cos(p2);
  const x = Math.cos(p1) * Math.sin(p2) - Math.sin(p1) * Math.cos(p2) * Math.cos(dl);
  return { distance, bearing: (Math.atan2(y, x) / RAD + 360) % 360 };
}

export function project(home, lat, lon) {
  const { distance, bearing } = distanceBearing(home, lat, lon);
  return { north: distance * Math.cos(bearing * RAD), east: distance * Math.sin(bearing * RAD), distance };
}

export function advance(lat, lon, speedMs, track, seconds) {
  const d = (speedMs * seconds) / EARTH_M;
  const p1 = lat * RAD;
  const t = track * RAD;
  const p2 = Math.asin(Math.sin(p1) * Math.cos(d) + Math.cos(p1) * Math.sin(d) * Math.cos(t));
  const dl = Math.atan2(Math.sin(t) * Math.sin(d) * Math.cos(p1), Math.cos(d) - Math.sin(p1) * Math.sin(p2));
  return { lat: p2 / RAD, lon: ((lon + dl / RAD + 540) % 360) - 180 };
}

// Velocity on the scope plane. Far from home, true north there is not straight up on the
// scope, so measure the movement on the plane instead of using the track angle directly.
export function projectVelocity(home, lat, lon, speedMs, track) {
  const seconds = 10;
  const a = project(home, lat, lon);
  const next = advance(lat, lon, speedMs, track, seconds);
  const b = project(home, next.lat, next.lon);
  return { north: (b.north - a.north) / seconds, east: (b.east - a.east) / seconds };
}
