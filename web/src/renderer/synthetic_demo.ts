import {
  type AudioDocumentMeta,
  type ChannelMode,
  type ParsedTile,
  type WaveformFrame,
  encodeQuantizedDb,
} from "../bridge/protocol";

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

export function makeSyntheticDemoWaveform(
  startSec: number,
  endSec: number,
  maxColumns: number,
  channelMode: ChannelMode,
): WaveformFrame {
  const sr = 48000;
  const t0 = Math.max(0, Math.min(24, startSec));
  const t1 = Math.max(t0 + 1 / sr, Math.min(24, endSec));
  const s0 = Math.floor(t0 * sr);
  const s1 = Math.ceil(t1 * sr);
  const numFrames = Math.max(1, s1 - s0);
  const dual = channelMode === "mono_mix" || channelMode === "stereo_pan";
  const lanes: 1 | 2 = dual ? 2 : 1;

  const evalLR = (t: number): [number, number] => {
    const f = 220 + 180 * Math.sin(t * 0.7);
    const burst = Math.exp(-Math.pow(((t % 2.0) - 0.5) / 0.035, 2));
    const l = 0.55 * Math.sin(2 * Math.PI * f * t) + 0.65 * burst * Math.sin(2 * Math.PI * 120 * t);
    const r = 0.52 * Math.sin(2 * Math.PI * f * t + 0.35) + 0.45 * burst * Math.sin(2 * Math.PI * 120 * t);
    return [l, r];
  };
  const pickSingle = (l: number, r: number): number => {
    if (channelMode === "left") return l;
    if (channelMode === "right") return r;
    if (channelMode === "side") return 0.5 * (l - r);
    return 0.5 * (l + r);
  };

  if (numFrames <= maxColumns * 2 && numFrames <= 4096) {
    const a0 = new Float32Array(numFrames);
    const a1 = dual ? new Float32Array(numFrames) : null;
    let maxPeak = 0;
    for (let i = 0; i < numFrames; i++) {
      const [l, r] = evalLR((s0 + i) / sr);
      if (dual && a1) {
        a0[i] = l;
        a1[i] = r;
        maxPeak = Math.max(maxPeak, Math.abs(l), Math.abs(r));
      } else {
        const v = pickSingle(l, r);
        a0[i] = v;
        maxPeak = Math.max(maxPeak, Math.abs(v));
      }
    }
    return {
      mode: "raw",
      lanes,
      isFloatPcm: true,
      hasClip: maxPeak >= 1.0,
      count: numFrames,
      sampleRate: sr,
      startSec: s0 / sr,
      endSec: (s0 + numFrames - 1) / sr,
      maxAbsPeak: maxPeak,
      envelopes: [],
      samples: dual && a1 ? [a0, a1] : [a0],
    };
  }

  const cols = Math.max(64, Math.min(2048, maxColumns));
  const e0 = new Float32Array(cols * 3);
  const e1 = dual ? new Float32Array(cols * 3) : null;
  let maxPeak = 0;
  for (let c = 0; c < cols; c++) {
    const tc0 = t0 + ((t1 - t0) * c) / cols;
    const tc1 = t0 + ((t1 - t0) * (c + 1)) / cols;
    let mn0 = 1e9,
      mx0 = -1e9,
      sq0 = 0;
    let mn1 = 1e9,
      mx1 = -1e9,
      sq1 = 0;
    const sub = 16;
    for (let k = 0; k < sub; k++) {
      const t = tc0 + ((tc1 - tc0) * (k + 0.5)) / sub;
      const [l, r] = evalLR(t);
      if (dual) {
        if (l < mn0) mn0 = l;
        if (l > mx0) mx0 = l;
        sq0 += l * l;
        if (r < mn1) mn1 = r;
        if (r > mx1) mx1 = r;
        sq1 += r * r;
        maxPeak = Math.max(maxPeak, Math.abs(l), Math.abs(r));
      } else {
        const v = pickSingle(l, r);
        if (v < mn0) mn0 = v;
        if (v > mx0) mx0 = v;
        sq0 += v * v;
        maxPeak = Math.max(maxPeak, Math.abs(v));
      }
    }
    e0[c * 3] = mn0;
    e0[c * 3 + 1] = mx0;
    e0[c * 3 + 2] = Math.sqrt(sq0 / sub);
    if (e1) {
      e1[c * 3] = mn1;
      e1[c * 3 + 1] = mx1;
      e1[c * 3 + 2] = Math.sqrt(sq1 / sub);
    }
  }
  return {
    mode: "envelope",
    lanes,
    isFloatPcm: true,
    hasClip: maxPeak >= 1.0,
    count: cols,
    sampleRate: sr,
    startSec: t0,
    endSec: t1,
    maxAbsPeak: maxPeak,
    envelopes: dual && e1 ? [e0, e1] : [e0],
    samples: [],
  };
}
