// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

// Which configured airspace home lies in. The entries come from the user's own reference
// material: nothing here may ever fill in, correct or guess one.
import { NM_M, distanceBearing } from './geo.js';

export const NO_AIRSPACE = { icao: '', label1: '', freq1: '', label2: '', freq2: '' };

function inPolygon(points, { lat, lon }) {
  let inside = false;
  for (let i = 0, j = points.length - 1; i < points.length; j = i, i += 1) {
    const [lat1, lon1] = points[i];
    const [lat2, lon2] = points[j];
    if ((lat1 > lat) !== (lat2 > lat) && lon < ((lon2 - lon1) * (lat - lat1)) / (lat2 - lat1) + lon1) inside = !inside;
  }
  return inside;
}

const contains = ({ polygon, center, radius_nm: radius }, home) => (polygon
  ? inPolygon(polygon, home)
  : distanceBearing(home, center.lat, center.lon).distance <= radius * NM_M);

// Where entries overlap, the highest priority wins, and the first of equals.
export function airspaceAt(airspaces = [], home) {
  const best = airspaces.filter((entry) => contains(entry.geometry, home))
    .reduce((chosen, entry) => (!chosen || entry.priority > chosen.priority ? entry : chosen), null);
  if (!best) return NO_AIRSPACE;
  const [one, two] = best.frequencies;
  const mhz = (frequency) => (frequency ? (frequency.khz / 1000).toFixed(3) : '');
  return { icao: best.icao, label1: one?.label ?? '', freq1: mhz(one), label2: two?.label ?? '', freq2: mhz(two) };
}
