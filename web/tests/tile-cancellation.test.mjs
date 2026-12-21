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

test("getPlayheadRtaLod keeps spectral resolution in Per-LOD adaptive STFT mode", () => {
  const manager = new TileManager({ MAX_TEXTURE_SIZE: 1, getParameter: () => 16384 }, async () => null, () => {});
  // Adaptive STFT pyramid: LOD 0 = 8192 down to LOD 5 = 512
  manager.setDocument("doc-adaptive", 1, [
    { lod: 0, tileWidth: 512, tileHeight: 4097, numTiles: 2, totalColumns: 1000, stepSec: 0.1, windowSize: 8192 },
    { lod: 1, tileWidth: 512, tileHeight: 2049, numTiles: 4, totalColumns: 2000, stepSec: 0.05, windowSize: 4096 },
    { lod: 2, tileWidth: 512, tileHeight: 1025, numTiles: 8, totalColumns: 4000, stepSec: 0.025, windowSize: 2048 },
    { lod: 3, tileWidth: 512, tileHeight: 513, numTiles: 16, totalColumns: 8000, stepSec: 0.0125, windowSize: 1024 },
    { lod: 4, tileWidth: 512, tileHeight: 257, numTiles: 32, totalColumns: 16000, stepSec: 0.00625, windowSize: 512 },
  ]);
  assert.equal(manager.getPlayheadRtaLod(), 2);

  // Fixed-window STFT pyramid: keeps finest LOD_max
  manager.setDocument("doc-fixed", 2, [
    { lod: 0, tileWidth: 512, tileHeight: 2049, numTiles: 2, totalColumns: 1000, stepSec: 0.1, windowSize: 4096 },
    { lod: 1, tileWidth: 512, tileHeight: 2049, numTiles: 4, totalColumns: 2000, stepSec: 0.05, windowSize: 4096 },
  ]);
  assert.equal(manager.getPlayheadRtaLod(), 1);
});

test("adaptive STFT LOD selection aligns to CSS width so HiDPI scaling does not prematurely shrink windows", () => {
  const lods = [
    { lod: 0, tileWidth: 512, tileHeight: 4097, numTiles: 2, totalColumns: 1000, stepSec: 0.04, windowSize: 8192 },
    { lod: 1, tileWidth: 512, tileHeight: 2049, numTiles: 4, totalColumns: 2000, stepSec: 0.01, windowSize: 4096 },
    { lod: 2, tileWidth: 512, tileHeight: 1025, numTiles: 8, totalColumns: 4000, stepSec: 0.002, windowSize: 2048 },
    { lod: 3, tileWidth: 512, tileHeight: 513, numTiles: 16, totalColumns: 8000, stepSec: 0.0005, windowSize: 1024 },
  ];
  const m100 = new TileManager({ MAX_TEXTURE_SIZE: 1, getParameter: () => 16384 }, async () => null, () => {});
  const m200 = new TileManager({ MAX_TEXTURE_SIZE: 1, getParameter: () => 16384 }, async () => null, () => {});
  m100.setDocument("a", 1, lods);
  m200.setDocument("a", 1, lods);

  // Same 3.0s visible span at 1200 CSS px: 100% DPI (1200 phys) vs 200% DPI (2400 phys) must select the same LOD
  const r100 = m100.requestVisibleTiles(0, 3.0, 1200, 1200);
  const r200 = m200.requestVisibleTiles(0, 3.0, 2400, 1200);
  assert.equal(r100.targetLod, r200.targetLod);
});

test("TileManager caps concurrent fetches and drops scrolled-off pending tiles before calling fetcher", () => {
  const launched = [];
  const manager = new TileManager(
    { MAX_TEXTURE_SIZE: 1, getParameter: () => 16384 },
    (docId, gen, lod, tileX) => {
      launched.push(`${lod}:${tileX}`);
      return new Promise(() => {});
    },
    () => {},
  );
  manager.setDocument("doc-throttle", 1, [
    { lod: 0, tileWidth: 512, tileHeight: 257, numTiles: 2, totalColumns: 1000, stepSec: 0.1 },
    { lod: 1, tileWidth: 512, tileHeight: 257, numTiles: 20, totalColumns: 10000, stepSec: 0.01 },
  ]);

  // Visible span [10s, 36s] at LOD 1 (tileDur = 5.12s): tiles 1..7 + LOD 0 (2 tiles) = 9 wanted tiles
  manager.requestVisibleTiles(10, 36, 1200, 1200);
  // Concurrency cap bounds native in-flight fetches to 6
  assert.equal(manager.stats.inflightCount, 6);
  // LOD 0 tiles and center visible tiles must launch before off-screen prefetch margin tiles
  assert.ok(launched.includes("0:0"));
  assert.ok(launched.includes("0:1"));
  assert.ok(launched.includes("1:4"));
  assert.ok(!launched.includes("1:0"));
});
