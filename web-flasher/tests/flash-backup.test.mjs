// Copyright (c) Meta Platforms, Inc. and affiliates.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

import assert from "node:assert/strict";
import test from "node:test";
import { saveBackup } from "../flash-backup.js";

const MB = 1024 * 1024;
function fake() {
  let file = new Blob();
  const parts = [];
  const reads = [];
  const loader = {
    IS_STUB: true,
    async readFlash(offset, size) {
      assert.equal(reads.length, trailers);
      reads.push(offset);
      return new Uint8Array(size).fill(offset / 262144);
    },
    transport: { async read() { trailers++; return new Uint8Array(16); } },
  };
  let trailers = 0;
  const handle = {
    async getFile() { return file; },
    async createWritable() {
      return {
        async write(data) { parts.push(data); },
        async close() { file = new Blob(parts); },
        async abort() { parts.length = 0; },
      };
    },
  };
  const run = (check = () => {}) => saveBackup(loader, MB, handle, check, () => {});
  return { loader, handle, reads, parts, run };
}

test("consume each trailer, reopen the saved file, compare every block, never overwrite", async () => {
  const { reads, handle, run } = fake();
  await run();
  assert.equal((await handle.getFile()).size, MB);
  assert.deepEqual(reads, [0, 1, 2, 3, 0, 1, 2, 3].map((n) => n * 262144));
  await assert.rejects(run(), /exists/);
});

test("stop on short USB frames, changed file, unsupported size or disconnected device", async () => {
  const { loader, run, handle, parts } = fake();
  await assert.rejects(saveBackup(loader, 0, handle), /Unsupported/);
  loader.transport.read = async () => new Uint8Array(15);
  await assert.rejects(run(), /Incomplete/);
  assert.equal(parts.length, 0);
  const changed = fake();
  const file = changed.handle.getFile;
  changed.handle.getFile = async () => (await file()).size ? new Blob([new Uint8Array(MB)]) : file();
  await assert.rejects(changed.run(), /differs/);
  const lost = fake();
  await assert.rejects(lost.run(() => { if (lost.reads.length > 1) throw Error("gone"); }), /gone/);
  assert.equal(lost.parts.length, 0);
});
