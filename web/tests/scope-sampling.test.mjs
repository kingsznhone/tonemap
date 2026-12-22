import assert from "node:assert/strict";
import test from "node:test";
import { ScopeSamplingGate, scopeResponseMatches } from "../src/renderer/ScopeSampling.ts";

test("stationary hover during playback requests once instead of every display frame", () => {
  const gate = new ScopeSamplingGate();
  let requests = 0;
  for (let i = 0; i < 240; i++) requests += Number(gate.shouldRequest("a", 12, true, true, (i * 1000) / 240));
  assert.equal(requests, 1);
  assert.equal(gate.shouldRequest("a", 13, true, true, 1000), true);
});

test("hidden scope skips work and refreshes on visibility, document or playback changes", () => {
  const gate = new ScopeSamplingGate();
  assert.equal(gate.shouldRequest("a", 12, true, true, 0), true);
  assert.equal(gate.shouldRequest("a", 13, true, false, 50), false);
  assert.equal(gate.shouldRequest("a", 12, true, true, 100), true);
  assert.equal(gate.shouldRequest("a", 12, false, true, 150), true);
  assert.equal(gate.shouldRequest("a", 12, false, true, 200), false);
  assert.equal(gate.shouldRequest("b", 12, false, true, 201), true);
  gate.invalidate();
  assert.equal(gate.shouldRequest("b", 12, false, true, 202), true);
});

test("scope request frequency is bounded on high-refresh displays", () => {
  const gate = new ScopeSamplingGate();
  let requests = 0;
  for (let i = 0; i < 240; i++)
    requests += Number(gate.shouldRequest("a", i / 240, true, true, (i * 1000) / 240));
  assert.equal(requests, 120);
});

test("slow playback responses remain usable and seeks discard stale samples", () => {
  assert.equal(scopeResponseMatches(10, 10.3, 0.3, true), true);
  assert.equal(scopeResponseMatches(10, 10, 0.3, true), true);
  assert.equal(scopeResponseMatches(10, 10.3, 0.3, false), false);
  assert.equal(scopeResponseMatches(10, 50, 0.3, true), false);
  assert.equal(scopeResponseMatches(10, 2, 0.3, true), false);
});

test("bandpass filter changes immediately trigger a fresh scope request even while stationary", () => {
  const gate = new ScopeSamplingGate();
  assert.equal(gate.shouldRequest("a", 12, false, true, 0, ""), true);
  assert.equal(gate.shouldRequest("a", 12, false, true, 10, ""), false);
  assert.equal(gate.shouldRequest("a", 12, false, true, 12, "20-120-48"), true);
  assert.equal(gate.shouldRequest("a", 12, false, true, 20, "20-120-48"), false);
  assert.equal(gate.shouldRequest("a", 12, false, true, 22, "200-800-48"), true);
  assert.equal(gate.shouldRequest("a", 12, false, true, 25, ""), true);
});
