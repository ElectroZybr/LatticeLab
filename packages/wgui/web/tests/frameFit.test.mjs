import test from "node:test";
import assert from "node:assert/strict";
import { computeFrameScale, mapPointerToFrame } from "../src/frameFit.js";

test("computeFrameScale matches 1:1 mode when contain is false", () => {
  assert.deepEqual(computeFrameScale(1200, 800, 600, 400, false), [2, 2]);
  assert.deepEqual(mapPointerToFrame(150, 200, 1200, 800, 600, 400, false), [150, 200]);
});

test("computeFrameScale and mapPointerToFrame fit landscape frame in taller canvas", () => {
  // 16:9 frame (1920x1080) inside 960x800 canvas: fit = 0.5 -> drawn 960x540, letterbox y=[130..670].
  const scale = computeFrameScale(960, 800, 1920, 1080, true);
  assert.ok(Math.abs(scale[0] - 1) < 1e-9);
  assert.ok(Math.abs(scale[1] - 800 / 540) < 1e-9);

  // Center of canvas maps to center of frame (960, 540).
  const center = mapPointerToFrame(480, 400, 960, 800, 1920, 1080, true);
  assert.ok(Math.abs(center[0] - 960) < 1e-9);
  assert.ok(Math.abs(center[1] - 540) < 1e-9);

  // Top edge of letterboxed video (y = 130) maps to y = 0 in frame coordinates.
  const topLeft = mapPointerToFrame(0, 130, 960, 800, 1920, 1080, true);
  assert.ok(Math.abs(topLeft[0]) < 1e-9);
  assert.ok(Math.abs(topLeft[1]) < 1e-9);
});

test("computeFrameScale fits portrait frame in wider canvas", () => {
  // 400x800 frame in 1200x800 canvas: fit = 1 -> drawn 400x800 centered x=[400..800].
  assert.deepEqual(computeFrameScale(1200, 800, 400, 800, true), [3, 1]);
  assert.deepEqual(mapPointerToFrame(400, 250, 1200, 800, 400, 800, true), [0, 250]);
});
