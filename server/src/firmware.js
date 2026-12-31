// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

// Offers a firmware image to the board, in pieces small enough for its receive buffer. The
// image is whatever `make publish` last put in the data directory. The board checks its
// signature, so nothing here needs to be trusted.
import { readFile, stat } from 'node:fs/promises';

const PIECE = 1536;
const DESCRIPTION = 32;            // of the app, after the image and segment headers
const DESCRIPTION_MAGIC = 0xabcd5432;

export class Firmware {
  #path;
  #changed = null;
  #image = null;
  #info = { id: '', version: '', size: 0 };

  constructor(path) {
    this.#path = path;
  }

  async info() {
    await this.#refresh();
    return this.#info;
  }

  // Null if there is no such image, or no longer.
  async piece(id, offset) {
    await this.#refresh();
    if (!this.#image || id !== this.#info.id || !Number.isInteger(offset) || offset < 0 || offset >= this.#image.length) return null;
    return this.#image.subarray(offset, offset + PIECE);
  }

  async #refresh() {
    const changed = await stat(this.#path).then((s) => `${s.mtimeMs} ${s.size}`, () => null);
    if (changed === this.#changed) return;
    this.#changed = changed;
    this.#image = null;
    this.#info = { id: '', version: '', size: 0 };
    const image = changed ? await readFile(this.#path).catch(() => null) : null;
    if (!image || image.length < 256 || image[0] !== 0xe9 || image.readUInt32LE(DESCRIPTION) !== DESCRIPTION_MAGIC) return;
    this.#image = image;
    this.#info = {
      id: image.toString('hex', DESCRIPTION + 144, DESCRIPTION + 152),
      version: image.toString('latin1', DESCRIPTION + 16, DESCRIPTION + 48).replace(/\0.*$/s, ''),
      size: image.length,
    };
  }
}
