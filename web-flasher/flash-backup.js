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


// No serial console, logs, network requests or persistent handles. Read in
// bounded blocks, then compare a second device read with the reopened file.
const BLOCK = 256 * 1024;
async function readBlock(loader, offset) {
  const bytes = await loader.readFlash(offset, BLOCK);
  // esptool-js returns after sending the last data ACK. Consume the
  // separate stub checksum frame now, before the next command can flush it.
  const trailer = await loader.transport.read(10000);
  if (!(bytes instanceof Uint8Array) || bytes.length !== BLOCK ||
      !(trailer instanceof Uint8Array) || trailer.length !== 16) throw Error("Incomplete read");
  return bytes;
}

export async function saveBackup(loader, size, handle, check, progress) {
  if (!loader.IS_STUB || ![1, 2, 4, 8, 16, 32].includes(size / 1048576)) throw Error("Unsupported flash");
  check();
  if ((await handle.getFile()).size !== 0) throw Error("File exists");
  const output = await handle.createWritable({ mode: "exclusive" });
  try {
    for (let offset = 0; offset < size; offset += BLOCK) {
      check();
      await output.write(await readBlock(loader, offset));
      progress((offset + BLOCK) / (2 * size));
    }
    check();
    if ((await handle.getFile()).size !== 0) throw Error("File changed");
    await output.close();
  } catch (error) {
    await output.abort().catch(() => {});
    throw error;
  }
  const saved = await handle.getFile();
  if (saved.size !== size) throw Error("Wrong backup length");
  for (let offset = 0; offset < size; offset += BLOCK) {
    check();
    const file = new Uint8Array(await saved.slice(offset, offset + BLOCK).arrayBuffer());
    const device = await readBlock(loader, offset);
    if (file.length !== BLOCK || !device.every((byte, i) => byte === file[i])) throw Error("Backup differs");
    progress((size + offset + BLOCK) / (2 * size));
  }
  check();
}
