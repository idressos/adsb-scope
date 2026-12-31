// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

import { parseArgs } from 'node:util';
import { AircraftDb } from './aircraft-db.js';
import { loadAirlines } from './airlines.js';
import { airspaceAt } from './airspace.js';
import { BoardLog } from './board-log.js';
import { Combiner } from './combiner.js';
import { loadConfig, watchConfig } from './config.js';
import { Firmware } from './firmware.js';
import { createHttpServer } from './http-server.js';
import { localSource, onlineSource, queryArea } from './http-source.js';
import { createRecorder, replayFile, replaySynthetic, stressFeed } from './replay.js';
import { RouteLookup } from './routes.js';
import { ScopeBuilder } from './scope-builder.js';
import { ScopeState } from './scope-state.js';
import { SeenStore } from './seen-store.js';
import { SourceManager } from './source-manager.js';

const here = (path) => new URL(path, import.meta.url).pathname;
const { values: args } = parseArgs({
  options: {
    config: { type: 'string', default: here('../config/config.yaml') },
    data: { type: 'string', default: here('../data') },
    replay: { type: 'string' },  // a recording, "synthetic" or "stress"
    record: { type: 'string' },
  },
});
const log = (message) => console.log(`${new Date().toLocaleTimeString('en-GB')} ${message}`);

let config;
try {
  config = loadConfig(args.config);
} catch (err) {
  console.error(err.code === 'ENOENT' ? `${args.config} not found. Copy config.example.yaml to it and set home.` : err.message);
  process.exit(1);
}

// Replays are made of invented or repeated aircraft, so they must not mark any as seen.
const seen = args.replay ? null : new SeenStore(`${args.data}/seen.txt`);
const builder = new ScopeBuilder({ seen, routes: args.replay ? null : new RouteLookup() });
const state = new ScopeState(builder, config);
const recorder = args.record ? createRecorder(args.record) : null;
const onFeed = (feed, news = feed) => {
  recorder?.write(feed);
  state.ingest(feed, news);
};

AircraftDb.load(`${args.data}/aircraft.csv.gz`).then(
  (db) => { builder.setDb(db); log(`aircraft database: ${db.size} entries`); },
  (err) => log(`no aircraft database (${err.code ?? err.message}). Run: make aircraft-db`),
);

loadAirlines(`${args.data}/airlines.js.gz`).then(
  (airlines) => builder.setAirlines(airlines),
  (err) => log(`no airline names (${err.code ?? err.message}). Run: make aircraft-db`),
);

// The kinds of source in use, each with its own manager: { receiver, online }. As "failover"
// they share one, which goes from the receiver to the online sources and back.
let managers = {};
let combiner = null;
function startSources() {
  const { use = 'combined', local, online = [] } = config.sources;
  const area = () => queryArea(config.home, config.radius_nm);
  const receiver = local && use !== 'online' ? [localSource(local)] : [];
  const services = use !== 'receiver' ? online.map((entry) => onlineSource(entry, area)) : [];
  combiner = new Combiner(onFeed);
  const kinds = use === 'failover' ? { failover: [...receiver, ...services] } : { receiver, online: services };
  managers = Object.fromEntries(Object.entries(kinds).filter(([, sources]) => sources.length > 0)
    .map(([kind, sources]) => {
      const target = combiner;
      return [kind, new SourceManager(sources, (feed, now) => target.add(kind, feed, now))];
    }));
}
const activeSources = () => Object.values(managers).map((manager) => manager.status().active).filter(Boolean).join(' + ');

let stopReplay = null;
if (args.replay === 'synthetic') stopReplay = replaySynthetic(() => config.home, onFeed);
else if (args.replay === 'stress') stopReplay = replaySynthetic(() => config.home, onFeed, stressFeed);
else if (args.replay) stopReplay = replayFile(args.replay, onFeed);
else startSources();

const watcher = watchConfig(args.config, (next) => {
  const sourcesChanged = JSON.stringify(next.sources) !== JSON.stringify(config.sources);
  if (JSON.stringify(next.listen) !== JSON.stringify(config.listen)) log('listen changed: restart to apply');
  config = next;
  state.setConfig(config);
  if (!args.replay && sourcesChanged) startSources();
  log('config reloaded');
}, (err) => log(`config not reloaded, keeping the old one. ${err.message}`));

// Say when data starts, stops or moves to another source, so that a quiet terminal is not
// mistaken for a hang and a failing source does not go unnoticed.
let receiving = false;
const reported = new Map();
function reportActivity() {
  for (const [kind, manager] of Object.entries(managers)) {
    const change = manager.status().last_switch;
    const before = reported.get(kind);
    if (change && change !== before) {
      const from = change.from ?? (before ? 'none' : null);
      if (from || !change.to) log(`${kind}: ${from ?? 'none'} -> ${change.to ?? 'none working, will retry'} (${change.reason})`);
      reported.set(kind, change);
    }
  }
  const { stale, aircraft_in_range: count } = state.status();
  if (stale !== receiving) return;
  receiving = !stale;
  const source = args.replay ? 'replay' : activeSources() || 'no working source';
  log(receiving ? `receiving from ${source}: ${count} aircraft in range` : 'no new data: nothing is asking, or the source is down (see /health)');
}

const timer = setInterval(() => {
  state.tick();
  reportActivity();
  for (const manager of Object.values(managers)) manager.step().catch((err) => log(`source error: ${err.stack}`));
}, 250);

const boardLog = new BoardLog(`${args.data}/board.csv`);
const server = createHttpServer({
  boardLog,
  state,
  demand: () => Object.values(managers).forEach((manager) => manager.demand()),
  firmware: new Firmware(`${args.data}/firmware.bin`),
  airspace: () => airspaceAt(config.airspaces, config.home),
  health: () => ({
    ...state.status(),
    active: args.replay ? `replay:${args.replay}` : activeSources() || null,
    seen_by: combiner?.counts(performance.now()) ?? {},
    sources: Object.fromEntries(Object.entries(managers).map(([kind, manager]) => [kind, manager.status()])),
    uptime_s: Math.round(process.uptime()),
    board: boardLog.latest,
    rss_mb: Math.round(process.memoryUsage().rss / 1048576),
  }),
});
const { host = '127.0.0.1', port = 8080 } = config.listen ?? {};
server.on('error', (err) => { console.error(`cannot listen on ${host}:${port}: ${err.message}`); process.exit(1); });
server.listen(port, host, () => {
  log(`running at http://${host}:${port}. This window stays busy; press Ctrl-C to stop.`);
  if (managers.online || managers.failover) log(`idle until something asks for aircraft. To try it, open http://${host}:${port}/scope.json and refresh after a few seconds.`);
});

for (const signal of ['SIGINT', 'SIGTERM']) {
  process.on(signal, async () => {
    clearInterval(timer);
    stopReplay?.();
    watcher.close();
    server.close();
    server.closeAllConnections();
    await recorder?.close();
    seen?.close();
    process.exit(0);
  });
}
