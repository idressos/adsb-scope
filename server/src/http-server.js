// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

import { createServer } from 'node:http';
import { NO_AIRSPACE } from './airspace.js';
import { NON_ICAO, decodeFrame } from './protocol.js';

const sameEtag = (header, etag) => header !== undefined
  && header.split(',').some((tag) => tag.trim().replace(/^W\//, '') === etag.replace(/^W\//, ''));

// The board reads this without a JSON parser, so it is one flat object on one line, with a
// known length, whose texts are plain ASCII with nothing that needs escaping.
function sendDetail(res, detail) {
  const plain = Object.fromEntries(Object.entries(detail).map(([key, value]) => [key, typeof value === 'string'
    ? value.normalize('NFKD').replace(/[\u0300-\u036f]/g, '').replace(/[^\x20-\x7e]|["\\]/g, ' ').slice(0, 60).trim() : value]));
  const body = JSON.stringify(plain);
  res.writeHead(200, { 'content-type': 'application/json', 'content-length': body.length, 'cache-control': 'no-store' });
  res.end(body);
}

export function createHttpServer({ state, demand, health, airspace = () => NO_AIRSPACE, firmware = null, boardLog = null }) {
  const answer = async (req, res) => {
    const { pathname, searchParams } = new URL(req.url, 'http://scope');
    const json = (status, body) => {
      const text = `${JSON.stringify(body, null, 2)}\n`;
      res.writeHead(status, { 'content-type': 'application/json', 'content-length': Buffer.byteLength(text), 'cache-control': 'no-store' });
      res.end(text);
    };
    if (req.method !== 'GET') return json(405, { error: 'GET only' });
    if (pathname === '/health') return json(200, health());
    if (boardLog && pathname === '/report') return boardLog.add(searchParams) ? sendDetail(res, {}) : json(400, { error: 'not a report' });
    if (firmware && pathname === '/firmware.json') return sendDetail(res, await firmware.info());
    if (firmware && pathname === '/firmware.bin') {
      const piece = await firmware.piece(searchParams.get('id'), Number(searchParams.get('offset') ?? NaN));
      if (!piece) return json(404, { error: 'no such firmware' });
      res.writeHead(200, { 'content-type': 'application/octet-stream', 'content-length': piece.length });
      return res.end(piece);
    }
    if (pathname === '/airspace.json') return sendDetail(res, airspace());
    const flight = /^\/flight\/(~?)([0-9a-f]{6})$/i.exec(pathname);
    if (flight) {
      demand();
      const detail = state.flight(parseInt(flight[2], 16) | (flight[1] ? NON_ICAO : 0));
      return detail ? sendDetail(res, detail) : json(404, { error: 'not in range' });
    }
    if (pathname !== '/scope.bin' && pathname !== '/scope.json') return json(404, { error: 'not found' });

    demand();
    const { frame, etag } = state.current();
    // Decoded from the binary, so the two cannot disagree.
    if (pathname === '/scope.json') return json(200, decodeFrame(frame));
    if (sameEtag(req.headers['if-none-match'], etag)) {
      res.writeHead(304, { etag });
      return res.end();
    }
    res.writeHead(200, { 'content-type': 'application/octet-stream', 'content-length': frame.length, etag, 'cache-control': 'no-cache' });
    return res.end(frame);
  };
  // Whatever goes wrong with one request must not take the server down with it.
  const server = createServer((req, res) => {
    answer(req, res).catch((err) => {
      if (err.code !== 'ERR_INVALID_URL') console.log(`request failed: ${err.stack}`);
      if (res.headersSent) return res.destroy();
      res.writeHead(err.code === 'ERR_INVALID_URL' ? 400 : 500, { 'content-length': 0 });
      return res.end();
    });
  });
  // Longer than the slowest poll interval, so the board can keep one connection open.
  server.keepAliveTimeout = 75_000;
  return server;
}
