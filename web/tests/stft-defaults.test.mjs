import assert from "node:assert/strict";
import test from "node:test";
import {
  clampZeroPadForWindow,
  defaultStftWindowSize,
  formatWindowDurationMs,
} from "../src/bridge/protocol.ts";

test("defaultStftWindowSize scales by sample rate tiers (~85 ms physical window)", () => {
  assert.equal(defaultStftWindowSize(8000), 1024);
  assert.equal(defaultStftWindowSize(12000), 1024);
  assert.equal(defaultStftWindowSize(16000), 2048);
  assert.equal(defaultStftWindowSize(24000), 2048);
  assert.equal(defaultStftWindowSize(44100), 4096);
  assert.equal(defaultStftWindowSize(48000), 4096);
  assert.equal(defaultStftWindowSize(88200), 8192);
  assert.equal(defaultStftWindowSize(96000), 8192);
  assert.equal(defaultStftWindowSize(192000), 16384);
  assert.equal(defaultStftWindowSize(384000), 32768);
});

test("clampZeroPadForWindow keeps linear FFT size within 32768", () => {
  assert.equal(clampZeroPadForWindow(4096, 4), 4);
  assert.equal(clampZeroPadForWindow(8192, 4), 4);
  assert.equal(clampZeroPadForWindow(16384, 4), 2);
  assert.equal(clampZeroPadForWindow(16384, 2), 2);
  assert.equal(clampZeroPadForWindow(32768, 4), 1);
  assert.equal(clampZeroPadForWindow(32768, 2), 1);
  assert.equal(clampZeroPadForWindow(128, 4), 4);
});

test("formatWindowDurationMs renders crisp ms and s labels", () => {
  assert.equal(formatWindowDurationMs(128, 48000), "2.7 ms");
  assert.equal(formatWindowDurationMs(4096, 48000), "85 ms");
  assert.equal(formatWindowDurationMs(8192, 96000), "85 ms");
  assert.equal(formatWindowDurationMs(32768, 24000), "1.37 s");
});
