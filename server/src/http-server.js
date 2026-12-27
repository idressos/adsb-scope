import { createServer } from 'node:http';
import { decodeFrame } from './protocol.js';

const sameEtag = (header, etag) => header !== undefined
  && header.split(',').some((tag) => tag.trim().replace(/^W\//, '') === etag.replace(/^W\//, ''));

export function createHttpServer({ state, demand, health }) {
  const server = createServer((req, res) => {
    const { pathname } = new URL(req.url, 'http://scope');
    const json = (status, body) => {
      res.writeHead(status, { 'content-type': 'application/json', 'cache-control': 'no-store' });
      res.end(`${JSON.stringify(body, null, 2)}\n`);
    };
    if (req.method !== 'GET') return json(405, { error: 'GET only' });
    if (pathname === '/health') return json(200, health());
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
  });
  // Longer than the slowest poll interval, so the board can keep one connection open.
  server.keepAliveTimeout = 75_000;
  return server;
}
