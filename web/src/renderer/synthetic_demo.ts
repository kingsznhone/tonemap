import { type AudioDocumentMeta, type ParsedTile, encodeQuantizedDb } from "../bridge/protocol";

export function createDemoDocumentMeta(): AudioDocumentMeta {
  return {
    docId: "demo-1",
    filePath: "Synthetic Sweep & Harmonics (48 kHz)",
    title: "Synthetic Demo",
    artist: "Tonemap",
    album: "",
    durationSec: 24.0,
    sampleRate: 48000,
    channels: 2,
    bitDepth: 24,
    bitrate: 2304000,
    codec: "pcm_f32",
    streams: [],
    initialGenerationId: 1,
    lodLevels: [
      { lod: 0, tileWidth: 512, tileHeight: 1025, numTiles: 1, totalColumns: 512, stepSec: 24 / 512 },
      { lod: 1, tileWidth: 512, tileHeight: 1025, numTiles: 2, totalColumns: 1024, stepSec: 24 / 1024 },
      { lod: 2, tileWidth: 512, tileHeight: 1025, numTiles: 4, totalColumns: 2048, stepSec: 24 / 2048 },
    ],
  };
}

export function makeSyntheticDemoTile(
  generationId: number,
  lod: number,
  tileX: number,
  durationSec: number,
): ParsedTile {
  const width = 512;
  const height = 1025;
  const stepSec = durationSec / (width * Math.pow(2, lod));
  const startSec = tileX * width * stepSec;
  const quantizedDb = new Uint16Array(width * height);

  for (let x = 0; x < width; x++) {
    const tSec = startSec + x * stepSec;
    const fFund = 220 + 180 * Math.sin(tSec * 0.7);
    const chirpHz = 1200 + 14000 * ((tSec % 6.0) / 6.0);
    for (let y = 0; y < height; y++) {
      const hz = (y / (height - 1)) * 24000;
      let db = -112 + 4 * Math.sin(x * 0.23 + y * 0.17);
      for (let h = 1; h <= 8; h++) {
        const dist = Math.abs(hz - fFund * h);
        if (dist < 180) db = Math.max(db, -12 - h * 6 - (dist / 180) * 65);
      }
      const cDist = Math.abs(hz - chirpHz);
      if (cDist < 320) db = Math.max(db, -6 - (cDist / 320) * 70);
      if (Math.abs((tSec % 2.0) - 0.5) < 0.03) db = Math.max(db, -18 - (hz / 24000) * 40);
      quantizedDb[y * width + x] = encodeQuantizedDb(db);
    }
  }

  return {
    generationId,
    width,
    height,
    startSec,
    stepSec,
    isStereo: false,
    rg8Bytes: new Uint8Array(quantizedDb.buffer),
    quantizedDb,
  };
}
