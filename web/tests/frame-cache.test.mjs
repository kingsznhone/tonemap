import test from "node:test";
import assert from "node:assert/strict";

import { SharedFrameCache } from "../src/bridge/frame_cache.ts";

test("SharedFrameCache: aborting one consumer does not cancel another awaiting the same in-flight frame", async () => {
  let fetchCalls = 0;
  let capturedSignal = null;
  let resolveFetch = null;

  const client = {
    fetchStereoRta(_docId, _timeSec, _meterOnly, signal) {
      fetchCalls++;
      capturedSignal = signal;
      return new Promise((resolve, reject) => {
        signal?.addEventListener("abort", () => reject(new DOMException("Aborted", "AbortError")));
        resolveFetch = resolve;
      });
    },
    fetchStereoScope() {
      return Promise.resolve(null);
    },
  };

  let clock = 100;
  const cache = new SharedFrameCache(client, { dedupWindowMs: 14, now: () => clock });

  const acA = new AbortController();
  const acB = new AbortController();

  const pA = cache.getRtaFrame("doc1", 1.25, false, acA.signal);
  // Advance clock beyond 14 ms while request is STILL in-flight: must still coalesce!
  clock = 150;
  const pB = cache.getRtaFrame("doc1", 1.25, true, acB.signal);

  assert.equal(fetchCalls, 1, "concurrent in-flight request must be coalesced even past dedupWindowMs");

  // Consumer A aborts while Consumer B still needs the frame
  acA.abort();
  await assert.rejects(pA, { name: "AbortError" });
  assert.equal(capturedSignal?.aborted, false, "underlying fetch must stay alive while Consumer B awaits");

  const fakeFrame = { timeSec: 1.25, peakL: 0.5, peakR: 0.5 };
  resolveFetch(fakeFrame);
  const resB = await pB;
  assert.equal(resB, fakeFrame);
});

test("SharedFrameCache: aborts underlying fetch only when all consumers abort or on clear()", async () => {
  let lastSignal = null;

  const client = {
    fetchStereoRta(_docId, _timeSec, _meterOnly, signal) {
      lastSignal = signal;
      return new Promise((_resolve, reject) => {
        signal?.addEventListener("abort", () => reject(new DOMException("Aborted", "AbortError")));
      });
    },
    fetchStereoScope(_docId, _timeSec, signal) {
      lastSignal = signal;
      return new Promise((_resolve, reject) => {
        signal?.addEventListener("abort", () => reject(new DOMException("Aborted", "AbortError")));
      });
    },
  };

  const cache = new SharedFrameCache(client);

  // Case 1: Both consumers abort -> underlying fetch must abort
  const ac1 = new AbortController();
  const ac2 = new AbortController();
  const p1 = cache.getRtaFrame("doc1", 2.0, false, ac1.signal);
  const p2 = cache.getRtaFrame("doc1", 2.0, false, ac2.signal);
  ac1.abort();
  await assert.rejects(p1, { name: "AbortError" });
  assert.equal(lastSignal?.aborted, false);
  ac2.abort();
  await assert.rejects(p2, { name: "AbortError" });
  assert.equal(lastSignal?.aborted, true, "underlying fetch must abort once refCount hits 0");

  // Case 2: clear() aborts an active in-flight scope fetch
  const pScope = cache.getScopeFrame("doc1", 3.0);
  const scopeSig = lastSignal;
  assert.equal(scopeSig?.aborted, false);
  cache.clear();
  assert.equal(scopeSig?.aborted, true, "clear() must abort in-flight requests");
  await assert.rejects(pScope, { name: "AbortError" });
});
