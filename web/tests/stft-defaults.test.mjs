import assert from "node:assert/strict";
import test from "node:test";
import {
  clampZeroPadForWindow,
  defaultStftWindowSize,
  formatTimeSec,
  formatTimestampFull,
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

test("clampZeroPadForWindow unlocks 1x..8x across all 128..32768 windows (up to 262144 FFT)", () => {
  assert.equal(clampZeroPadForWindow(4096, 8), 8);
  assert.equal(clampZeroPadForWindow(8192, 8), 8);
  assert.equal(clampZeroPadForWindow(16384, 8), 8);
  assert.equal(clampZeroPadForWindow(32768, 8), 8);
  assert.equal(clampZeroPadForWindow(32768, 4), 4);
  assert.equal(clampZeroPadForWindow(32768, 2), 2);
  assert.equal(clampZeroPadForWindow(128, 8), 8);
});

test("formatWindowDurationMs renders crisp ms and s labels", () => {
  assert.equal(formatWindowDurationMs(128, 48000), "2.7 ms");
  assert.equal(formatWindowDurationMs(4096, 48000), "85 ms");
  assert.equal(formatWindowDurationMs(8192, 96000), "85 ms");
  assert.equal(formatWindowDurationMs(32768, 24000), "1.37 s");
});

test("formatTimeSec switches cleanly from MM:SS to H:MM:SS for multi-hour audio", () => {
  assert.equal(formatTimeSec(0), "00:00");
  assert.equal(formatTimeSec(65), "01:05");
  assert.equal(formatTimeSec(3599), "59:59");
  assert.equal(formatTimeSec(3600), "1:00:00");
  assert.equal(formatTimeSec(10865), "3:01:05");
  assert.equal(formatTimeSec(3661.25, true), "1:01:01.250");
  assert.equal(formatTimeSec(61.5, true), "01:01.500");
});

test("formatTimestampFull always formats as hh:mm:ss.fff", () => {
  assert.equal(formatTimestampFull(0), "00:00:00.000");
  assert.equal(formatTimestampFull(-5), "00:00:00.000");
  assert.equal(formatTimestampFull(Number.NaN), "00:00:00.000");
  assert.equal(formatTimestampFull(74.952), "00:01:14.952");
  assert.equal(formatTimestampFull(3661.25), "01:01:01.250");
  assert.equal(formatTimestampFull(36000.009), "10:00:00.009");
});
