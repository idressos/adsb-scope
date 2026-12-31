// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

// Online sources. All of them answer "every aircraft within a radius of a point" in the
// readsb format, so a provider is only its URL, key, and limits.
import { NM_M } from './geo.js';

export const PROVIDERS = {
  // Free, no key. 1 request a second. Personal, non-commercial; must be credited with a link.
  // https://github.com/adsbfi/opendata
  adsb_fi: {
    url: ({ lat, lon, nm }) => `https://opendata.adsb.fi/api/v3/lat/${lat}/lon/${lon}/dist/${nm}`,
    minIntervalMs: 1100,
    defaultPollMs: 2000,
    credit: 'adsb.fi (https://adsb.fi)',
  },
  // Free without a key at 500 requests a day; keys raise that, sponsor keys the most. ODbL.
  // https://api.adsb.lol/docs
  adsb_lol: {
    url: ({ lat, lon, nm }) => `https://api.adsb.lol/v2/point/${lat}/${lon}/${nm}`,
    keyHeader: 'x-api-key',
    minIntervalMs: 1100,
    defaultPollMs: 12000,
    credit: 'adsb.lol (https://adsb.lol), ODbL 1.0',
  },
  // Key required. Free plan 300,000 requests a month; from EUR 9 for 1,000,000. CC BY-SA 4.0.
  // https://flyitalyadsb.com/en/data/api/
  flyitaly: {
    url: ({ lat, lon, nm }) => `https://api.flyitalyadsb.com/v2/lat/${lat}/lon/${lon}/dist/${Math.ceil(nm * NM_M / 1000)}`,
    keyHeader: 'X-Api-Key',
    keyRequired: true,
    minIntervalMs: 2100,
    defaultPollMs: 9000,
    credit: 'FlyItalyADSB (https://flyitalyadsb.com), CC BY-SA 4.0',
  },
  // Key required, paid only: from USD 25 a month for 250,000 requests.
  // https://airplanes.live/api-plans/
  airplanes_live: {
    url: ({ lat, lon, nm }) => `https://api.airplanes.live/v2/point/${lat}/${lon}/${nm}`,
    keyHeader: 'X-API-Key',
    keyRequired: true,
    minIntervalMs: 1100,
    defaultPollMs: 11000,
    credit: 'airplanes.live (https://airplanes.live)',
  },
};
