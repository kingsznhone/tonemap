import type { AudioDocumentMeta } from "../bridge/protocol";

/**
 * Injects the standard 13-byte PNG `sRGB` chunk (Perceptual intent = 0, CRC32 = 0xAECE1CE9)
 * right after `IHDR` if not already present, ensuring WYSIWYG color reproduction across
 * Windows HDR/ACM, macOS Display-P3, and all color-managed image viewers.
 */
function ensurePngSrgbChunk(pngBytes: Uint8Array): Uint8Array {
  if (pngBytes.length < 33) return pngBytes;
  const scanLimit = Math.min(pngBytes.length - 4, 256);
  for (let i = 33; i < scanLimit; i++) {
    const a = pngBytes[i];
    const b = pngBytes[i + 1];
    const c = pngBytes[i + 2];
    const d = pngBytes[i + 3];
    if (
      (a === 0x73 && b === 0x52 && c === 0x47 && d === 0x42) || // "sRGB"
      (a === 0x69 && b === 0x43 && c === 0x43 && d === 0x50) // "iCCP"
    ) {
      return pngBytes;
    }
  }
  const srgbChunk = new Uint8Array([
    0x00, 0x00, 0x00, 0x01, 0x73, 0x52, 0x47, 0x42, 0x00, 0xae, 0xce, 0x1c, 0xe9,
  ]);
  const out = new Uint8Array(pngBytes.length + srgbChunk.length);
  out.set(pngBytes.subarray(0, 33), 0);
  out.set(srgbChunk, 33);
  out.set(pngBytes.subarray(33), 33 + srgbChunk.length);
  return out;
}

export async function compositeCanvasToSrgbPngBlob(
  glCanvas: HTMLCanvasElement,
  staticOverlayCanvas: HTMLCanvasElement | null,
  doc: AudioDocumentMeta | null,
  dpr: number,
  marginLeft: number,
  marginTop: number,
  drawOverlayExtras?: (ctx: CanvasRenderingContext2D) => void,
): Promise<Blob | null> {
  const out = document.createElement("canvas");
  out.width = glCanvas.width;
  out.height = glCanvas.height;
  const ctx = out.getContext("2d", { colorSpace: "srgb" });
  if (!ctx) return null;

  ctx.drawImage(glCanvas, 0, 0);
  if (staticOverlayCanvas) {
    ctx.drawImage(staticOverlayCanvas, 0, 0);
  }
  drawOverlayExtras?.(ctx);

  if (doc) {
    ctx.save();
    ctx.scale(dpr, dpr);
    ctx.textAlign = "left";
    ctx.textBaseline = "middle";
    const name = doc.title || doc.filePath.split(/[\\/]/).pop() || "";
    const bitStr = doc.bitDepth > 0 ? ` ${doc.bitDepth}-bit` : "";
    const label = `${name}  |  ${doc.codec.toUpperCase()} ${(doc.sampleRate / 1000).toFixed(1)} kHz ${doc.channels}ch${bitStr}`;
    ctx.font = "600 11px 'Cascadia Mono', ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
    const tw = ctx.measureText(label).width;
    ctx.fillStyle = "rgba(11, 13, 18, 0.82)";
    ctx.fillRect(marginLeft + 8, marginTop + 8, tw + 16, 22);
    ctx.fillStyle = "#e6eaf2";
    ctx.fillText(label, marginLeft + 16, marginTop + 19);
    ctx.restore();
  }

  const rawBlob = await new Promise<Blob | null>((resolve) => {
    out.toBlob((b) => resolve(b), "image/png");
  });
  if (!rawBlob) return null;

  const buf = new Uint8Array(await rawBlob.arrayBuffer());
  const tagged = ensurePngSrgbChunk(buf);
  const copy = new Uint8Array(tagged.byteLength);
  copy.set(tagged);
  return new Blob([copy], { type: "image/png" });
}

export function blobToDataUrl(blob: Blob): Promise<string> {
  return new Promise<string>((resolve) => {
    const reader = new FileReader();
    reader.onloadend = () => resolve(typeof reader.result === "string" ? reader.result : "");
    reader.readAsDataURL(blob);
  });
}
