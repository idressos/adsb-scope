// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

import { readFileSync, watch } from 'node:fs';
import { basename, dirname, resolve } from 'node:path';
import Ajv from 'ajv/dist/2020.js';
import { parse } from 'yaml';
import { PROVIDERS } from './providers.js';

const schema = JSON.parse(readFileSync(new URL('../config/config.schema.json', import.meta.url), 'utf8'));
const validate = new Ajv({ allErrors: true, strictTypes: false, strictTuples: false }).compile(schema);

export function parseConfig(text) {
  const config = parse(text);
  const problems = validate(config) ? [] : validate.errors.map((e) => `${e.instancePath || '/'} ${e.message}`);
  if (problems.length === 0) {
    try {
      new Intl.DateTimeFormat('en', { timeZone: config.timezone ?? 'UTC' });
    } catch {
      problems.push(`/timezone "${config.timezone}" is not a known timezone`);
    }
    const { use = 'combined', local, online = [] } = config.sources;
    if (use === 'receiver' && !local) problems.push('/sources/use is receiver, but there is no local source');
    if (use === 'online' && online.length === 0) problems.push('/sources/use is online, but there is no online source');
    online.forEach(({ provider, api_key: key }, i) => {
      if (PROVIDERS[provider].keyRequired && !key) problems.push(`/sources/online/${i} ${provider} needs an api_key`);
    });
  }
  if (problems.length > 0) throw new Error(`invalid config:\n  ${problems.join('\n  ')}`);
  return config;
}

export const loadConfig = (path) => parseConfig(readFileSync(path, 'utf8'));

// Watches the directory, because editors replace the file rather than write into it.
export function watchConfig(path, onChange, onError) {
  const file = basename(resolve(path));
  let timer;
  return watch(dirname(resolve(path)), (_event, name) => {
    if (name !== file) return;
    clearTimeout(timer);
    timer = setTimeout(() => {
      try {
        onChange(loadConfig(path));
      } catch (err) {
        onError(err);
      }
    }, 200);
  });
}
