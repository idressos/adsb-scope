// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

// Wire format. docs/PROTOCOL.md is the source of truth.
import { createHash } from 'node:crypto';

export const MAGIC = 0x504f4353;
export const VERSION = 1;
export const MAX_TARGETS = 40;
export const HEADER_BYTES = 24;
export const RECORD_BYTES = 44;
export const UNKNOWN_I16 = -32768;
export const UNKNOWN_SQUAWK = 0xffff;
export const UNKNOWN_HEADING = 0xff;
export const NON_ICAO = 1 << 24;

export const HEADER_FLAG = { stale: 1, emergency: 2, watchlist: 4 };
export const TARGET_FLAG = {
  onGround: 1, watchlist: 2, emergency: 4, military: 8, firstSighting: 16, rapidDescent: 32, orbiting: 64,
};

const clamp = (value, min, max) => Math.min(max, Math.max(min, Math.round(value)));
const u16 = (value) => clamp(value, 0, 0xffff);
const i16 = (value) => clamp(value, -32767, 32767);
const i16OrUnknown = (value) => (value === null ? UNKNOWN_I16 : i16(value));

const packFlags = (bits, set) => Object.entries(bits).reduce((acc, [name, bit]) => (set[name] ? acc | bit : acc), 0);
const unpackFlags = (bits, value) => Object.fromEntries(Object.entries(bits).map(([name, bit]) => [name, (value & bit) !== 0]));

function writeText(buf, offset, length, text) {
  const clean = (text ?? '').replace(/[^\x20-\x7e]/g, ' ').slice(0, length).padEnd(length, ' ');
  buf.write(clean, offset, length, 'latin1');
}

export function encodeFrame({ flags, sequence, serverTime, feedAgeMs, total, utcOffsetMin, targets }) {
  if (targets.length > MAX_TARGETS) throw new RangeError(`${targets.length} targets in one frame`);
  const buf = Buffer.alloc(HEADER_BYTES + targets.length * RECORD_BYTES);
  buf.writeUInt32LE(MAGIC, 0);
  buf.writeUInt8(VERSION, 4);
  buf.writeUInt8(packFlags(HEADER_FLAG, flags), 5);
  buf.writeUInt16LE(targets.length, 6);
  buf.writeUInt32LE(sequence >>> 0, 8);
  buf.writeUInt16LE(u16(total), 18);
  buf.writeInt16LE(i16(utcOffsetMin), 20);
  stampFrame(buf, serverTime, feedAgeMs);

  targets.forEach((t, i) => {
    const o = HEADER_BYTES + i * RECORD_BYTES;
    buf.writeUInt32LE(t.icao >>> 0, o);
    buf.writeInt16LE(i16(t.northM / 10), o + 4);
    buf.writeInt16LE(i16(t.eastM / 10), o + 6);
    buf.writeInt16LE(i16(t.velNorthMs * 10), o + 8);
    buf.writeInt16LE(i16(t.velEastMs * 10), o + 10);
    buf.writeInt16LE(i16OrUnknown(t.altitudeFt === null ? null : t.altitudeFt / 25), o + 12);
    buf.writeInt16LE(i16OrUnknown(t.verticalRateFpm), o + 14);
    buf.writeUInt16LE(t.squawk ?? UNKNOWN_SQUAWK, o + 16);
    buf.writeUInt8(t.headingDeg === null ? UNKNOWN_HEADING : Math.round(t.headingDeg / 2) % 180, o + 18);
    buf.writeUInt8(packFlags(TARGET_FLAG, t.flags), o + 19);
    buf.writeUInt8(t.category, o + 20);
    buf.writeUInt8(t.palette, o + 21);
    writeText(buf, o + 22, 8, t.callsign);
    writeText(buf, o + 30, 8, t.registration);
    writeText(buf, o + 38, 4, t.type);
    buf.writeUInt16LE(u16(t.ageS * 10), o + 42);
  });
  return buf;
}

// The two fields that move between requests while the frame itself stays the same.
export function stampFrame(buf, serverTime, feedAgeMs) {
  buf.writeUInt32LE(serverTime >>> 0, 12);
  buf.writeUInt16LE(u16(feedAgeMs), 16);
  return buf;
}

export function frameEtag(buf) {
  const hash = createHash('sha256').update(buf.subarray(0, 12)).update(buf.subarray(18)).digest('hex');
  return `W/"${hash.slice(0, 16)}"`;
}

export function decodeFrame(buf) {
  if (buf.length < HEADER_BYTES || buf.readUInt32LE(0) !== MAGIC) throw new Error('not a scope frame');
  if (buf.readUInt8(4) !== VERSION) throw new Error(`unsupported version ${buf.readUInt8(4)}`);
  const count = buf.readUInt16LE(6);
  if (count > MAX_TARGETS || buf.length !== HEADER_BYTES + count * RECORD_BYTES) throw new Error('bad length');
  const orNull = (value, unknown) => (value === unknown ? null : value);
  const text = (from, length) => buf.toString('latin1', from, from + length).trimEnd();
  return {
    version: VERSION,
    flags: unpackFlags(HEADER_FLAG, buf.readUInt8(5)),
    count,
    sequence: buf.readUInt32LE(8),
    serverTime: buf.readUInt32LE(12),
    feedAgeMs: buf.readUInt16LE(16),
    total: buf.readUInt16LE(18),
    utcOffsetMin: buf.readInt16LE(20),
    targets: Array.from({ length: count }, (_, i) => {
      const o = HEADER_BYTES + i * RECORD_BYTES;
      const icao = buf.readUInt32LE(o);
      const altitude = orNull(buf.readInt16LE(o + 12), UNKNOWN_I16);
      const heading = orNull(buf.readUInt8(o + 18), UNKNOWN_HEADING);
      return {
        icao24: (icao & NON_ICAO ? '~' : '') + (icao & 0xffffff).toString(16).padStart(6, '0'),
        northM: buf.readInt16LE(o + 4) * 10,
        eastM: buf.readInt16LE(o + 6) * 10,
        velNorthMs: buf.readInt16LE(o + 8) / 10,
        velEastMs: buf.readInt16LE(o + 10) / 10,
        altitudeFt: altitude === null ? null : altitude * 25,
        verticalRateFpm: orNull(buf.readInt16LE(o + 14), UNKNOWN_I16),
        squawk: orNull(buf.readUInt16LE(o + 16), UNKNOWN_SQUAWK),
        headingDeg: heading === null ? null : heading * 2,
        flags: unpackFlags(TARGET_FLAG, buf.readUInt8(o + 19)),
        category: buf.readUInt8(o + 20),
        palette: buf.readUInt8(o + 21),
        callsign: text(o + 22, 8),
        registration: text(o + 30, 8),
        type: text(o + 38, 4),
        ageS: buf.readUInt16LE(o + 42) / 10,
      };
    }),
  };
}
