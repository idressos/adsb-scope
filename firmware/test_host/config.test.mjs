// Runs the firmware's own config code on this PC and holds it to config.schema.json: for
// every case, the C code and the schema must agree on whether it is valid.
import assert from 'node:assert/strict';
import { execFileSync, spawnSync } from 'node:child_process';
import { existsSync, mkdtempSync, readFileSync, rmSync } from 'node:fs';
import { createRequire } from 'node:module';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import test, { after } from 'node:test';

const here = (path) => new URL(path, import.meta.url).pathname;
const require = createRequire(here('../../server/package.json'));
const Ajv = require('ajv/dist/2020.js').default;
const schema = new Ajv({ allErrors: true }).compile(JSON.parse(readFileSync(here('../config/config.schema.json'), 'utf8')));

const cjson = here('../managed_components/espressif__cjson/cJSON');
assert.ok(existsSync(join(cjson, 'cJSON.c')), 'cJSON is missing: run make build once first');
const dir = mkdtempSync(join(tmpdir(), 'config-test-'));
after(() => rmSync(dir, { recursive: true }));
const cli = join(dir, 'cli');
execFileSync(process.env.CC ?? 'cc', [
  '-std=gnu17', '-Wall', '-Wextra', '-Werror', '-g', '-fsanitize=address,undefined', '-I', here('../components/config/include'), '-I', cjson,
  here('config_cli.c'), here('../components/config/config.c'), join(cjson, 'cJSON.c'), '-lm', '-o', cli,
], { stdio: 'inherit' });

const run = (texts) => {
  const result = spawnSync(cli, { input: texts.map((text) => `${text}\0`).join('') });
  assert.equal(result.status, 0, result.stderr.toString());
  return result.stdout.toString().split('\0').slice(0, -1);
};
const parseCommented = (text) => JSON.parse(text.replace(/^\s*\/\/.*$/gm, ''));
const defaults = () => parseCommented(readFileSync(here('../config/config.default.json'), 'utf8'));

test('the built-in defaults are exactly config.default.json', () => {
  assert.equal(execFileSync(cli, ['defaults']).toString(), readFileSync(here('../config/config.default.json'), 'utf8'));
});

test('the firmware and the schema accept and reject the same values', () => {
  const values = {
    transport: ['wifi', 'ble', 'lora', '', 1, null],
    'wifi.ssid': ['', 'Home', 'with "quotes" and \\ // slashes', 'é'.repeat(16), 'x'.repeat(32), 'x'.repeat(33), 5],
    'wifi.password': ['', '1234567', '12345678', 'p'.repeat(63), 'a'.repeat(64), 'g'.repeat(64), 'a'.repeat(65), 12345678],
    'wifi.hostname': ['a', 'adsb-scope', '-a', 'a-', '', 'a_b', 'h'.repeat(32), 'h'.repeat(33)],
    'server.host': ['', '192.168.1.10', 'x'.repeat(253), 'x'.repeat(254)],
    'server.port': [0, 1, 65535, 65536, 80.5, '80', -1, 1e10],
    'server.poll_ms': [999, 1000, 60000, 60001],
    'ble.device_name': ['', 'x', 'x'.repeat(29), 'x'.repeat(30)],
    'ble.pairing_pin': ['', '123456', '12345', '1234567', '12345a'],
    'display.brightness': [0, 255, 256, -1, true],
    'display.idle_dim_s': [0, 86400, 86401],
    'display.default_range_nm': [4, 5, 37, 160, 161, 40.5],
    'display.auto_rotate': [true, false, 1],
    'alerts.squawk': [true, false, 1, 'true', null],
    'alerts.volume': [0, 100, 101, -1],
    'alerts.typo': [true],
    'nonsense.key': [1],
  };
  const cases = [{}, [], 'text', { transport: 'wifi' }, { transport: 'wifi', wifi: 5 }, { wifi: {} }];
  for (const [name, list] of Object.entries(values)) {
    for (const value of list) {
      const config = defaults();
      const [section, key] = name.split('.');
      if (key) (config[section] ??= {})[key] = value;
      else config[section] = value;
      cases.push(config);
    }
  }
  const results = run(cases.map((c) => JSON.stringify(c)));
  cases.forEach((config, i) => {
    assert.equal(results[i].startsWith('OK '), schema(config), `${JSON.stringify(config).slice(0, 300)}\n${results[i].slice(0, 120)}`);
    if (results[i].startsWith('OK ') && Object.keys(config).length === 6) assert.deepEqual(parseCommented(results[i].slice(3)), config);
  });
  assert.ok(cases.length > 60);
});

test('errors point at the problem', () => {
  const text = readFileSync(here('../config/config.default.json'), 'utf8');
  const [missingComma, typo, quoted, cut] = run([
    text.replace('"transport": "wifi",', '"transport": "wifi"'),
    text.replace('"ssid"', '"sssid"'),
    text.replace('8080', '"8080"'),
    text.slice(0, 200),
  ]);
  assert.match(missingComma, /^ERR not valid JSON near line 4 /);
  assert.match(typo, /^ERR unknown setting "wifi\.sssid"/);
  assert.match(quoted, /^ERR server\.port must be a number, no quotes/);
  assert.match(cut, /^ERR not valid JSON/);
});

test('comments, a byte order mark and Windows line endings are accepted', () => {
  const results = run([
    '\uFEFF{\r\n/* block\r\n comment */ "transport": "ble", // end\r\n "wifi": { "ssid": "a//b /* c */" } }\r\n',
    '{ "transport": "wifi" /* never closed',
  ]);
  assert.equal(parseCommented(results[0].slice(3)).wifi.ssid, 'a//b /* c */');
  assert.match(results[1], /^ERR/);
});

test('garbage never crashes the parser', () => {
  const text = readFileSync(here('../config/config.default.json'), 'utf8');
  let seed = 1;
  const random = (n) => { seed = (seed * 1103515245 + 12345) % 2147483648; return seed % n; };
  const mangled = Array.from({ length: 5000 }, () => {
    const chars = [...text];
    for (let i = random(6); i >= 0; i -= 1) chars[random(chars.length)] = String.fromCharCode(1 + random(126));
    return chars.join('').slice(0, random(4) ? undefined : random(text.length));
  });
  assert.equal(run(mangled).length, mangled.length);
});
