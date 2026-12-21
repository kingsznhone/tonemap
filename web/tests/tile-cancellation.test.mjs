import assert from "node:assert/strict";
import test from "node:test";
import { readFile } from "node:fs/promises";
import { stripTypeScriptTypes } from "node:module";

// Node requires extensions for runtime imports. Keep the production bundler import intact.
const source = (await readFile(new URL("../src/renderer/tile_manager.ts", import.meta.url), "utf8"))
  .replace('"../bridge/protocol"', JSON.stringify(new URL("../src/bridge/protocol.ts", import.meta.url).href));
const { TileManager } = await import(`data:text/javascript;base64,${Buffer.from(stripTypeScriptTypes(source)).toString("base64")}`);

test("a late aborted tile cannot remove its replacement request or upload obsolete data", async () => {
  const requests = [];
  const manager = new TileManager({ MAX_TEXTURE_SIZE: 1, getParameter: () => 16384 },
    (...args) => new Promise((resolve, reject) => requests.push({ args, resolve, reject })), () => {});
  let uploads = 0;
  manager.uploadTile = () => uploads++;
  manager.setDocument("a", 1, []);
  manager.enqueueFetch(1, 0, "key");
  manager.abortAllInflight();
  manager.enqueueFetch(1, 0, "key");
  requests[0].resolve({ generationId: 1, width: 512, height: 512 });
  await Promise.resolve();
  assert.equal(manager.stats.inflightCount, 1);
  assert.equal(uploads, 0);
  requests[1].resolve({ generationId: 1, width: 512, height: 512 });
  await Promise.resolve();
  assert.equal(manager.stats.inflightCount, 0);
  assert.equal(uploads, 1);
});

test("a late tile rejection cannot cancel the replacement request tracking", async () => {
  const requests = [];
  const manager = new TileManager({ MAX_TEXTURE_SIZE: 1, getParameter: () => 16384 },
    () => new Promise((resolve, reject) => requests.push({ resolve, reject })), () => {});
  manager.setDocument("a", 1, []);
  manager.enqueueFetch(1, 0, "key");
  manager.abortAllInflight();
  manager.enqueueFetch(1, 0, "key");
  requests[0].reject(new DOMException("aborted", "AbortError"));
  await Promise.resolve();
  await Promise.resolve();
  assert.equal(manager.stats.inflightCount, 1);
  requests[1].resolve(null);
  await Promise.resolve();
  assert.equal(manager.stats.inflightCount, 0);
});
