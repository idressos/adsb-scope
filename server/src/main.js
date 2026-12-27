import { parseArgs } from 'node:util';
import { AircraftDb } from './aircraft-db.js';
import { loadAirlines } from './airlines.js';
import { airspaceAt } from './airspace.js';
import { BoardLog } from './board-log.js';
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
const onFeed = (feed) => {
  recorder?.write(feed);
  state.ingest(feed);
};

AircraftDb.load(`${args.data}/aircraft.csv.gz`).then(
  (db) => { builder.setDb(db); log(`aircraft database: ${db.size} entries`); },
  (err) => log(`no aircraft database (${err.code ?? err.message}). Run: make aircraft-db`),
);

loadAirlines(`${args.data}/airlines.js.gz`).then(
  (airlines) => builder.setAirlines(airlines),
  (err) => log(`no airline names (${err.code ?? err.message}). Run: make aircraft-db`),
);

let manager = null;
function startSources() {
  const { local, online = [] } = config.sources;
  const area = () => queryArea(config.home, config.radius_nm);
  manager = new SourceManager([
    ...(local?.enabled ? [localSource(local)] : []),
    ...online.map((entry) => onlineSource(entry, area)),
  ], onFeed);
}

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
  if (manager && sourcesChanged) startSources();
  log('config reloaded');
}, (err) => log(`config not reloaded, keeping the old one. ${err.message}`));

// Say when data starts, stops or moves to another source, so that a quiet terminal is not
// mistaken for a hang and a failing source does not go unnoticed.
let receiving = false;
let reportedSwitch = null;
function reportActivity() {
  const change = manager?.status().last_switch ?? null;
  if (change && change !== reportedSwitch) {
    if (change.from || !change.to) log(`source: ${change.from ?? 'none'} -> ${change.to ?? 'none working, will retry'} (${change.reason})`);
    else if (reportedSwitch) log(`source: ${change.to} (${change.reason})`);
    reportedSwitch = change;
  }
  const { stale, aircraft_in_range: count } = state.status();
  if (stale !== receiving) return;
  receiving = !stale;
  const source = manager ? manager.status().active ?? 'no working source' : 'replay';
  log(receiving ? `receiving from ${source}: ${count} aircraft in range` : 'no new data: nothing is asking, or the source is down (see /health)');
}

const timer = setInterval(() => {
  state.tick();
  reportActivity();
  manager?.step().catch((err) => log(`source error: ${err.stack}`));
}, 250);

const boardLog = new BoardLog(`${args.data}/board.csv`);
const server = createHttpServer({
  boardLog,
  state,
  demand: () => manager?.demand(),
  firmware: new Firmware(`${args.data}/firmware.bin`),
  airspace: () => airspaceAt(config.airspaces, config.home),
  health: () => ({
    ...state.status(),
    ...(manager ? manager.status() : { active: `replay:${args.replay}` }),
    uptime_s: Math.round(process.uptime()),
    board: boardLog.latest,
    rss_mb: Math.round(process.memoryUsage().rss / 1048576),
  }),
});
const { host = '127.0.0.1', port = 8080 } = config.listen ?? {};
server.on('error', (err) => { console.error(`cannot listen on ${host}:${port}: ${err.message}`); process.exit(1); });
server.listen(port, host, () => {
  log(`running at http://${host}:${port}. This window stays busy; press Ctrl-C to stop.`);
  if (manager) log(`idle until something asks for aircraft. To try it, open http://${host}:${port}/scope.json and refresh after a few seconds.`);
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
