import assert from "node:assert/strict";
import { test } from "node:test";
import { formatValue, parseInput } from "../src/controls/format.js";

test("formatValue keeps numbers up to 14 characters plain and compresses longer numbers to scientific notation", () => {
  assert.equal(formatValue(0, "float"), "0");
  assert.equal(formatValue(12345678901234, "int"), "12345678901234");
  assert.equal(formatValue(0.00001234568, "float"), "0.00001234568");

  for (const [value, type, expected] of [
    [1e14, "float", "1e+14"],
    [1e15, "int", "1e+15"],
    [123456789012345, "int", "1.234568e+14"],
    [-0.0000012345678, "float", "-1.234568e-6"],
  ]) {
    const formatted = formatValue(value, type);
    assert.equal(formatted, expected);
    assert.ok(formatted.length <= 14);
    assert.equal(parseInput(formatted, type), Number(expected));
  }
});
