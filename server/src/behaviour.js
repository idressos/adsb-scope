// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

// Notices two kinds of unusual flying from one aircraft's reports.
import { NM_M, distanceBearing } from './geo.js';

// Ordinary descents stay below about 3,500 ft/min; an emergency descent is 5,000 and more.
const DESCENT_FPM = -5000;
const DESCENT_FLOOR_FT = 3000;
const DESCENT_HOLD_MS = 5000;

// Two full turns the same way within 20 minutes without getting far: circling, or a hold.
const ORBIT_DEGREES = 720;
const ORBIT_WINDOW_MS = 20 * 60_000;
const ORBIT_DRIFT_M = 10 * NM_M;
const MARK_EVERY_MS = 30_000;

export class Behaviour {
  rapidDescent = false;
  orbiting = false;
  #descentSince = null;
  #track = null;
  #turned = 0;
  #marks = [];

  update({ verticalRateFpm, altitudeFt, onGround, track, lat, lon }, now) {
    if (verticalRateFpm !== null && verticalRateFpm <= DESCENT_FPM && altitudeFt !== null && altitudeFt >= DESCENT_FLOOR_FT) {
      this.#descentSince ??= now;
    } else {
      this.#descentSince = null;
    }
    this.rapidDescent = this.#descentSince !== null && now - this.#descentSince >= DESCENT_HOLD_MS;

    if (onGround || track === null) return;
    if (this.#track !== null) this.#turned += ((track - this.#track + 540) % 360) - 180;
    this.#track = track;
    this.#marks = this.#marks.filter((mark) => now - mark.at <= ORBIT_WINDOW_MS);
    this.orbiting = this.#marks.some((mark) => Math.abs(this.#turned - mark.turned) >= ORBIT_DEGREES
      && distanceBearing({ lat: mark.lat, lon: mark.lon }, lat, lon).distance <= ORBIT_DRIFT_M);
    if (this.#marks.length === 0 || now - this.#marks.at(-1).at >= MARK_EVERY_MS) this.#marks.push({ at: now, turned: this.#turned, lat, lon });
  }
}
