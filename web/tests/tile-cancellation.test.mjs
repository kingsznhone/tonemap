import assert from "node:assert/strict";
import test from "node:test";
import { readFile } from "node:fs/promises";
import { stripTypeScriptTypes } from "node:module";

// Node requires extensions for runtime imports. Keep the production bundler import intact.
const source = (await readFile(new URL("../src/renderer/tile_manager.ts", import.meta.url), "utf8"))
  .replace('"../bridge/protocol"', JSON.stringify(new URL("../src/bridge/protocol.ts", import.meta.url).href))
  .replace('"./freq_scale"', JSON.stringify(new URL("../src/renderer/freq_scale.ts", import.meta.url).href));
const { TileManager } = await import(
  `data:text/javascript;base64,${Buffer.from(stripTypeScriptTypes(source)).toString("base64")}`
);

test("a late aborted tile cannot remove its replacement request or upload obsolete data", async () => {
  const requests = [];
  const manager = new TileManager(
    { MAX_TEXTURE_SIZE: 1, getParameter: () => 16384 },
    (...args) => new Promise((resolve, reject) => requests.push({ args, resolve, reject })),
    () => {},
  );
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
  const manager = new TileManager(
    { MAX_TEXTURE_SIZE: 1, getParameter: () => 16384 },
    () => new Promise((resolve, reject) => requests.push({ resolve, reject })),
    () => {},
  );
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
  const manager = new TileManager(
    { MAX_TEXTURE_SIZE: 1, getParameter: () => 16384 },
    async () => null,
    () => {},
  );
  // Adaptive STFT pyramid: LOD 0 = 8192 down to LOD 5 = 512
  manager.setDocument("doc-adaptive", 1, [
    {
      lod: 0,
      tileWidth: 512,
      tileHeight: 4097,
      numTiles: 2,
      totalColumns: 1000,
      stepSec: 0.1,
      windowSize: 8192,
    },
    {
      lod: 1,
      tileWidth: 512,
      tileHeight: 2049,
      numTiles: 4,
      totalColumns: 2000,
      stepSec: 0.05,
      windowSize: 4096,
    },
    {
      lod: 2,
      tileWidth: 512,
      tileHeight: 1025,
      numTiles: 8,
      totalColumns: 4000,
      stepSec: 0.025,
      windowSize: 2048,
    },
    {
      lod: 3,
      tileWidth: 512,
      tileHeight: 513,
      numTiles: 16,
      totalColumns: 8000,
      stepSec: 0.0125,
      windowSize: 1024,
    },
    {
      lod: 4,
      tileWidth: 512,
      tileHeight: 257,
      numTiles: 32,
      totalColumns: 16000,
      stepSec: 0.00625,
      windowSize: 512,
    },
  ]);
  assert.equal(manager.getPlayheadRtaLod(), 2);

  // Fixed-window STFT pyramid: keeps finest LOD_max
  manager.setDocument("doc-fixed", 2, [
    {
      lod: 0,
      tileWidth: 512,
      tileHeight: 2049,
      numTiles: 2,
      totalColumns: 1000,
      stepSec: 0.1,
      windowSize: 4096,
    },
    {
      lod: 1,
      tileWidth: 512,
      tileHeight: 2049,
      numTiles: 4,
      totalColumns: 2000,
      stepSec: 0.05,
      windowSize: 4096,
    },
  ]);
  assert.equal(manager.getPlayheadRtaLod(), 1);
});

test("adaptive STFT LOD selection aligns to CSS width so HiDPI scaling does not prematurely shrink windows", () => {
  const lods = [
    {
      lod: 0,
      tileWidth: 512,
      tileHeight: 4097,
      numTiles: 2,
      totalColumns: 1000,
      stepSec: 0.04,
      windowSize: 8192,
    },
    {
      lod: 1,
      tileWidth: 512,
      tileHeight: 2049,
      numTiles: 4,
      totalColumns: 2000,
      stepSec: 0.01,
      windowSize: 4096,
    },
    {
      lod: 2,
      tileWidth: 512,
      tileHeight: 1025,
      numTiles: 8,
      totalColumns: 4000,
      stepSec: 0.002,
      windowSize: 2048,
    },
    {
      lod: 3,
      tileWidth: 512,
      tileHeight: 513,
      numTiles: 16,
      totalColumns: 8000,
      stepSec: 0.0005,
      windowSize: 1024,
    },
  ];
  const m100 = new TileManager(
    { MAX_TEXTURE_SIZE: 1, getParameter: () => 16384 },
    async () => null,
    () => {},
  );
  const m200 = new TileManager(
    { MAX_TEXTURE_SIZE: 1, getParameter: () => 16384 },
    async () => null,
    () => {},
  );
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

test("getNextTile and sampleColumnSlice interpolate seamlessly across adjacent tile boundaries", () => {
  const manager = new TileManager(
    { MAX_TEXTURE_SIZE: 1, getParameter: () => 16384 },
    async () => null,
    () => {},
  );
  manager.setDocument("doc-stitch", 1, [
    { lod: 0, tileWidth: 4, tileHeight: 2, numTiles: 2, totalColumns: 8, stepSec: 0.5 },
  ]);
  // Quantized dB encoding: q = round(((db + 160) / 180) * 65535)
  const enc = (db) => Math.round(((db + 160) / 180) * 65535);
  const t0 = {
    key: "doc-stitch:1:0:0",
    docId: "doc-stitch",
    generationId: 1,
    lod: 0,
    tileX: 0,
    width: 4,
    height: 2,
    texHeight: 2,
    startSec: 0.0,
    stepSec: 0.5,
    endSec: 2.0,
    freqAxis: "log",
    freqMinHz: 20,
    freqMaxHz: 20000,
    isStereo: false,
    texture: {},
    // Row 0: cols [-60, -60, -60, -40], Row 1: cols [-80, -80, -80, -20]
    quantizedDb: new Uint16Array([
      enc(-60),
      enc(-60),
      enc(-60),
      enc(-40),
      enc(-80),
      enc(-80),
      enc(-80),
      enc(-20),
    ]),
    byteSize: 16,
    lastUsedFrame: 1,
  };
  const t1 = {
    ...t0,
    key: "doc-stitch:1:0:1",
    tileX: 1,
    startSec: 2.0,
    endSec: 4.0,
    texture: {},
    // Row 0 col 0 = -20, Row 1 col 0 = -60
    quantizedDb: new Uint16Array([
      enc(-20),
      enc(-20),
      enc(-20),
      enc(-20),
      enc(-60),
      enc(-60),
      enc(-60),
      enc(-60),
    ]),
  };
  manager.cache.set(t0.key, t0);
  manager.cache.set(t1.key, t1);

  assert.equal(manager.getNextTile(t0), t1);
  assert.equal(manager.getNextTile(t1), null);

  // Midpoint between t0 col 3 (t = 1.5s) and t1 col 0 (t = 2.0s) is t = 1.75s
  const out = new Float32Array(2);
  const n = manager.sampleColumnSlice(1.75, out);
  assert.equal(n, 2);
  assert.ok(Math.abs(out[0] - -30.0) < 0.05, `expected -30 dB, got ${out[0]}`);
  assert.ok(Math.abs(out[1] - -40.0) < 0.05, `expected -40 dB, got ${out[1]}`);
});

test("TileManager accounts for both GPU VRAM and CPU bytes and enforces hard eviction cap (F-10)", () => {
  const gl = { MAX_TEXTURE_SIZE: 1, getParameter: () => 16384, deleteTexture: () => {} };
  const manager = new TileManager(
    gl,
    async () => null,
    () => {},
  );
  manager.setDocument("doc-mem", 1, [
    { lod: 0, tileWidth: 512, tileHeight: 256, numTiles: 1, totalColumns: 512, stepSec: 0.1 },
    { lod: 1, tileWidth: 512, tileHeight: 256, numTiles: 20, totalColumns: 10240, stepSec: 0.01 },
  ]);

  // Simulate 6 protected visible LOD-1 tiles each accounting for 128 MB (768 MB > 512 MB cap).
  const oneTileBytes = 128 * 1024 * 1024;
  for (let i = 0; i < 6; i++) {
    const key = `doc-mem:1:1:${i}`;
    manager.visibleKeys.add(key);
    manager.cache.set(key, {
      key,
      docId: "doc-mem",
      generationId: 1,
      lod: 1,
      tileX: i,
      width: 512,
      height: 256,
      texHeight: 256,
      startSec: i,
      stepSec: 0.01,
      endSec: i + 1,
      freqAxis: "linear",
      freqMinHz: 0,
      freqMaxHz: 24000,
      isStereo: false,
      texture: {},
      quantizedDb: new Uint16Array(4),
      vramBytes: oneTileBytes / 2,
      cpuBytes: oneTileBytes / 2,
      byteSize: oneTileBytes,
      lastUsedFrame: i + 1,
    });
    manager.cacheBytes += oneTileBytes;
    manager.vramCacheBytes += oneTileBytes / 2;
  }

  manager.evictLruIfNeeded();
  assert.ok(
    manager.stats.totalCacheMb <= 512,
    `expected combined cache <= 512 MB, got ${manager.stats.totalCacheMb} MB`,
  );
  assert.ok(manager.stats.vramMb < manager.stats.totalCacheMb, "totalCacheMb must include CPU bytes");
});

test("TileManager retains previous-generation tiles as a seamless backdrop until the new generation covers the viewport", () => {
  let deletedTextures = 0;
  const gl = {
    MAX_TEXTURE_SIZE: 1,
    getParameter: () => 16384,
    deleteTexture: () => {
      deletedTextures++;
    },
  };
  const manager = new TileManager(
    gl,
    () => new Promise(() => {}),
    () => {},
  );
  const lods = [{ lod: 0, tileWidth: 512, tileHeight: 128, numTiles: 1, totalColumns: 512, stepSec: 0.1 }];
  manager.setDocument("doc-swap", 1, lods);
  const oldTile = {
    key: "doc-swap:1:0:0",
    docId: "doc-swap",
    generationId: 1,
    lod: 0,
    tileX: 0,
    width: 512,
    height: 128,
    texHeight: 128,
    startSec: 0,
    stepSec: 0.1,
    endSec: 51.2,
    freqAxis: "linear",
    freqMinHz: 0,
    freqMaxHz: 24000,
    isStereo: false,
    texture: { id: "old" },
    quantizedDb: new Uint16Array(4),
    vramBytes: 1024,
    cpuBytes: 1024,
    byteSize: 2048,
    lastUsedFrame: 1,
  };
  manager.cache.set(oldTile.key, oldTile);

  // Switch to generation 2 on the same document: old tile must NOT be deleted yet and must draw as backdrop.
  manager.setDocument("doc-swap", 2, lods);
  assert.equal(deletedTextures, 0);
  assert.equal(manager.stats.isTransitioning, true);
  const mid = manager.requestVisibleTiles(0, 51.2, 512, 512);
  assert.equal(mid.drawTiles.length, 1);
  assert.equal(mid.drawTiles[0].generationId, 1);

  // Rapidly switching to generation 3 before gen 2 arrives must preserve gen 1 backdrop without flashing black.
  manager.setDocument("doc-swap", 3, lods);
  assert.equal(deletedTextures, 0);
  assert.equal(manager.stats.isTransitioning, true);

  // Once generation 3 tile arrives covering the viewport, old backdrop is released cleanly.
  const newTile = { ...oldTile, key: "doc-swap:3:0:0", generationId: 3, texture: { id: "new" } };
  manager.cache.set(newTile.key, newTile);
  const done = manager.requestVisibleTiles(0, 51.2, 512, 512);
  assert.equal(done.drawTiles.length, 1);
  assert.equal(done.drawTiles[0].generationId, 3);
  assert.equal(manager.stats.isTransitioning, false);
  assert.equal(deletedTextures, 1);

  // Switching to a different document immediately clears all tiles.
  manager.setDocument("doc-other", 1, lods);
  assert.equal(deletedTextures, 2);
  assert.equal(manager.stats.isTransitioning, false);
});
