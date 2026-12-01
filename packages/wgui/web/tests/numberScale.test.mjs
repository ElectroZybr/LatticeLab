import assert from "node:assert/strict";
import { test } from "node:test";
import { parseInput, roundGesture } from "../src/controls/format.js";
import { dragSensitivity, dragStep, numberScale, sliderStep, stepPercent, stepUnits } from "../src/controls/numberScale.js";

test("linear scale keeps both endpoints when the step does not divide the range", () => {
  const scale = numberScale(-2, 3, 40, "linear", true);
  assert.deepEqual([0, 1, 2, scale.last].map(scale.value), [-2, 0, 2, 3]);
  assert.equal(scale.position(3), scale.last);
  assert.equal(scale.position(-9), 0);
});

test("a percentage applies to the track before the logarithmic scale", () => {
  const scale = numberScale(1, 10000, 25, "log", false);
  for (let tick = 0; tick <= scale.last; tick++) {
    const expected = 10 ** tick;
    assert.ok(Math.abs(scale.value(tick) / expected - 1) < 1e-12);
    assert.equal(scale.position(expected), tick);
  }
  const partial = numberScale(0, 100, 30, "linear", false);
  assert.deepEqual([0, 1, 2, 3, 4].map(partial.value), [0, 30, 60, 90, 100]);
  assert.equal(partial.position(96), 4);
});

test("percentages round-trip through the existing absolute step config", () => {
  assert.equal(stepPercent(0.05, -1, 1), 2.5);
  assert.equal(stepUnits(2.5, -1, 1), 0.05);
  assert.equal(stepUnits(25, -Number.MAX_VALUE, Number.MAX_VALUE), Number.MAX_VALUE / 2);
  assert.equal(stepPercent(Number.MAX_VALUE / 2, -Number.MAX_VALUE, Number.MAX_VALUE), 25);
});

test("effective editor settings use the active value for relative sensitivity", () => {
  const relative = { sensitivity: 0.01, relativeSensitivity: true };
  const fixed = { sensitivity: 0.05, relativeSensitivity: false };
  assert.equal(dragSensitivity(-2, relative, false), 0.02);
  assert.equal(dragSensitivity(0, relative, false), 0.01);
  assert.equal(dragSensitivity(70, fixed, false), 0.05);
  assert.equal(dragSensitivity(70, undefined, true), 1);
  assert.equal(dragStep(undefined, false), 0);
  assert.equal(dragStep(undefined, true), 1);
  assert.equal(sliderStep(0, 20, undefined, false), 0.1);
  assert.equal(sliderStep(0, 20, undefined, true), 5);
  assert.equal(sliderStep(0, 20, { configuredStep: 2 }, false), 10);
});

test("gesture values use the precision of their step and keep tiny ranges usable", () => {
  assert.equal(roundGesture(0.30000000000000004, 0.1), 0.3);
  assert.equal(roundGesture(0.000002465947, 0.00000003), 0.000002466);
  assert.equal(roundGesture(1000000.0012345678, 0.001), 1000000.0012);
  const linear = numberScale(0.1, 0.9, 25, "linear", false);
  assert.equal(linear.value(1), 0.3);
  const log = numberScale(1e-7, 1e-3, 0.1, "log", false);
  assert.equal(log.value(1), 0.00000010093);
  assert.ok(log.value(2) > log.value(1));
  assert.equal(parseInput("0.30000000000000004", "float"), 0.30000000000000004);
});

test("logarithmic scale moves by equal ratios and linear works across zero", () => {
  const scale = numberScale(0.001, 1, 0, "log", false);
  assert.equal(scale.value(0), 0.001);
  assert.ok(Math.abs(scale.value(scale.last / 3) - 0.01) < 1e-14);
  assert.equal(scale.position(0.1), Math.round(scale.last * 2 / 3));
  assert.equal(scale.value(scale.last), 1);
  const linear = numberScale(-Number.MAX_VALUE, Number.MAX_VALUE, 0, "linear", false);
  assert.equal(linear.position(0), linear.last / 2);
  assert.equal(linear.value(linear.last / 2), 0);
});
