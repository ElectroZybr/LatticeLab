import assert from "node:assert/strict";
import { test } from "node:test";
import type { UnitMetadata } from "../src/panel/param/types.ts";
import {
  convertRulesRange,
  fromDisplayValue,
  isConvertingUnit,
  resolveDisplayUnit,
  resolveUnitSelection,
  toDisplayValue,
} from "../src/panel/param/units.ts";

const lengthUnit: UnitMetadata = {
  symbol: "m",
  name: "meter",
  quantity: "length",
  scale: 1,
  offset: 0,
  displayBase: "m",
  displayPrefix: "",
  units: [
    { symbol: "m", display: "m", name: "meter", scale: 1, families: ["si"] },
    { symbol: "in", display: "in", name: "inch", scale: 0.0254 },
  ],
  prefixes: [
    { symbol: "u", display: "µ", name: "micro", scale: 1e-6, family: "si" },
    { symbol: "m", display: "m", name: "milli", scale: 1e-3, family: "si" },
    { symbol: "k", display: "k", name: "kilo", scale: 1e3, family: "si" },
  ],
};

const tempUnit: UnitMetadata = {
  symbol: "K",
  name: "kelvin",
  quantity: "temperature",
  scale: 1,
  offset: 0,
  displayBase: "K",
  units: [
    { symbol: "K", display: "K", name: "kelvin", scale: 1, offset: 0 },
    { symbol: "C", display: "°C", name: "celsius", scale: 1, offset: 273.15 },
  ],
};

test("resolveUnitSelection matches base, display, and prefixed symbols", () => {
  assert.deepEqual(resolveUnitSelection(lengthUnit, "m"), { base: "m", prefix: "" });
  assert.deepEqual(resolveUnitSelection(lengthUnit, "in"), { base: "in", prefix: "" });
  assert.deepEqual(resolveUnitSelection(lengthUnit, "km"), { base: "m", prefix: "k" });
  assert.deepEqual(resolveUnitSelection(lengthUnit, "µm"), { base: "m", prefix: "u" });
  assert.deepEqual(resolveUnitSelection(tempUnit, "°C"), { base: "C", prefix: "" });
  assert.equal(resolveUnitSelection(lengthUnit, "kin"), null);
});

test("resolveDisplayUnit, toDisplayValue, and fromDisplayValue convert scalars, vectors, offsets, and ints", () => {
  const mm = resolveDisplayUnit(lengthUnit, "mm", null);
  assert.ok(mm);
  assert.equal(mm.symbol, "mm");
  assert.equal(isConvertingUnit(lengthUnit, mm), true);
  assert.equal(toDisplayValue(1.5, lengthUnit, mm), 1500);
  assert.deepEqual(toDisplayValue([0.5, 2], lengthUnit, mm), [500, 2000]);
  assert.equal(fromDisplayValue(1500, "float", lengthUnit, mm), 1.5);
  assert.equal(fromDisplayValue(1499.6, "int", lengthUnit, mm), 1);

  const celsius = resolveDisplayUnit(tempUnit, undefined, { base: "C", prefix: "" });
  assert.ok(celsius);
  assert.equal(celsius.symbol, "°C");
  assert.ok(Math.abs((toDisplayValue(273.15, tempUnit, celsius) as number) - 0) < 1e-9);
  assert.ok(Math.abs((fromDisplayValue(100, "float", tempUnit, celsius) as number) - 373.15) < 1e-9);
});

test("convertRulesRange maps rules and effectiveRange into display units", () => {
  const km = resolveDisplayUnit(lengthUnit, "km", null);
  const ranged = convertRulesRange({ min: 0, max: 10000 }, [500, 2500], lengthUnit, km);
  assert.equal(ranged.min, 0.5);
  assert.equal(ranged.max, 2.5);
});
