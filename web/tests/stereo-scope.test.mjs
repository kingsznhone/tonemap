import assert from "node:assert/strict";
import test from "node:test";
import { StereoScopeRenderer } from "../src/renderer/StereoScopeRenderer.ts";

function setup(dpr = 1) {
  function context() {
    return {
      points: [],
      fills: [],
      clears: 0,
      strokes: [],
      save() {},
      restore() {},
      setTransform() {},
      arc() {},
      clip() {},
      beginPath() {
        this.points = [];
      },
      moveTo(x, y) {
        this.points.push([x, y, "move"]);
      },
      lineTo(x, y) {
        this.points.push([x, y, "line"]);
      },
      stroke() {
        this.strokes.push({ points: [...this.points], color: this.strokeStyle, width: this.lineWidth });
      },
      fillRect() {
        this.fills.push({ color: this.fillStyle, operation: this.globalCompositeOperation });
      },
      clearRect() {
        this.clears++;
      },
      fillText() {},
      drawImage() {},
    };
  }
  const visible = context();
  const trace = context();
  const backdrop = context();
  const layer = { width: 300, height: 150, getContext: () => trace };
  const backdropLayer = { width: 300, height: 150, getContext: () => backdrop };
  let created = 0;
  const canvas = {
    width: 300,
    height: 150,
    ownerDocument: {
      defaultView: { devicePixelRatio: dpr },
      createElement: () => (++created === 1 ? layer : backdropLayer),
    },
    getContext: () => visible,
    getBoundingClientRect: () => ({ width: 184, height: 184 }),
  };
  return { renderer: new StereoScopeRenderer(canvas), visible, trace, backdrop, canvas, layer };
}

function frame(pairs, correlation = 1, balance = 0) {
  return { count: pairs.length / 2, samples: new Float32Array(pairs), correlation, balance };
}

test("full-scale mono retains distinct peak positions without flattened axes", () => {
  const { renderer, trace } = setup();
  renderer.render(frame([0, 0, 0.75, 0.75, 1, 1, -1, -1]), false, 0);
  assert.deepEqual(
    trace.strokes[0].points.map((p) => p.slice(0, 2)),
    [
      [92, 92],
      [92, 32],
      [92, 12],
      [92, 172],
    ],
  );
  assert.equal(trace.strokes[0].width, 0.75);
  assert.equal(trace.fills.length, 0, "no synthetic bright points");
});

test("anti-phase and single-channel traces follow the correct axes", () => {
  const { renderer, trace } = setup();
  renderer.render(frame([1, -1, -1, 1], -1), false, 0);
  assert.deepEqual(
    trace.strokes.at(-1).points.map((p) => p.slice(0, 2)),
    [
      [12, 92],
      [172, 92],
    ],
  );
  renderer.render(frame([1, 0, -1, 0], 0, -1), false, 1);
  assert.deepEqual(
    trace.strokes.at(-1).points.map((p) => p.slice(0, 2)),
    [
      [52, 52],
      [132, 132],
    ],
  );
});

test("quadrature sine produces a circle with unchanged radius", () => {
  const { renderer, trace } = setup();
  const pairs = [];
  for (let i = 0; i < 96; i++) pairs.push(Math.sin((i * Math.PI) / 48), Math.cos((i * Math.PI) / 48));
  renderer.render(frame(pairs, 0), false, 0);
  for (const [x, y] of trace.strokes.at(-1).points) {
    assert.ok(Math.abs(Math.hypot(x - 92, y - 92) - 80 / Math.SQRT2) < 0.00001);
  }
});

test("90 ms halves trace intensity regardless of update interval", () => {
  const f = frame([0, 0, 0.5, 0.5]);
  function remaining(times) {
    const { renderer, trace } = setup();
    renderer.render(f, false, 0);
    for (const t of times) renderer.render(f, true, t);
    return trace.fills.reduce((v, fill) => {
      assert.equal(fill.operation, "destination-out");
      return v * (1 - Number(fill.color.match(/, ([\d.e+-]+)\)$/)[1]));
    }, 1);
  }
  assert.ok(Math.abs(remaining([90]) - 0.5) < 1e-12);
  assert.ok(Math.abs(remaining([15, 30, 45, 60, 75, 90]) - 0.5) < 1e-12);
});

test("seek, pause, resize and long gaps clear old trace instead of accumulating it", () => {
  const { renderer, trace, canvas, layer } = setup(2);
  const f = frame([0, 0, 0.5, 0.5]);
  renderer.render(f, false, 0);
  assert.equal(canvas.width, 368);
  assert.equal(layer.width, 368);
  renderer.render(f, true, 16);
  assert.equal(trace.clears, 1);
  renderer.render(f, false, 32);
  renderer.render(f, true, 400);
  canvas.getBoundingClientRect = () => ({ width: 200, height: 200 });
  renderer.render(f, true, 416);
  assert.equal(trace.clears, 4);
});

test("nonfinite samples break the trace without drawing invented connections", () => {
  const { renderer, trace } = setup();
  renderer.render(frame([0, 0, NaN, 1, 0.5, 0.5, 1, 1]), false, 0);
  assert.deepEqual(
    trace.strokes.at(-1).points.map((p) => p[2]),
    ["move", "move", "line"],
  );
});

test("scope graticule is cached until canvas dimensions change", () => {
  const { renderer, backdrop, canvas } = setup();
  const f = frame([0, 0, 0.5, 0.5]);
  renderer.render(f, false, 0);
  const strokes = backdrop.strokes.length;
  renderer.render(f, true, 16);
  assert.equal(backdrop.strokes.length, strokes);
  canvas.getBoundingClientRect = () => ({ width: 200, height: 200 });
  renderer.render(f, true, 32);
  assert.equal(backdrop.strokes.length, strokes * 2);
});

test("explicit resize() avoids per-frame getBoundingClientRect() and resets trail on size change", () => {
  const { renderer, trace, canvas, layer } = setup();
  let rectCalls = 0;
  canvas.getBoundingClientRect = () => {
    rectCalls++;
    return { width: 184, height: 184 };
  };
  const f = frame([0, 0, 0.5, 0.5]);
  renderer.resize(200, 200, 2);
  assert.equal(canvas.width, 400);
  assert.equal(layer.width, 400);
  renderer.render(f, true, 0);
  renderer.render(f, true, 16);
  assert.equal(rectCalls, 0, "render() must not call getBoundingClientRect() after explicit resize()");
  assert.equal(trace.clears, 1);

  renderer.resize(220, 220, 2);
  renderer.render(f, true, 32);
  assert.equal(rectCalls, 0);
  assert.equal(trace.clears, 2, "changing size via resize() must clear prior trace on next render");
});
