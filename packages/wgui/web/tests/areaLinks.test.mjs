import assert from "node:assert/strict";
import { test } from "node:test";
import { areaSides, inferAreaLinks, sideSource, updateAreaLinks } from "../src/areaLinks.js";
import { drag, edgeGrab, linesOf } from "../src/areas.js";

const area = (name, x, y, w, h, links = {}) => ({ id: name, name, group: name, x, y, w, h, links });
const size = { width: 800, height: 600 };

test("a split sidebar has one outer divider and an independent horizontal divider", () => {
  const areas = inferAreaLinks([area("navigation", 0, 0, 240, 360), area("details", 0, 360, 240, 240)], size);
  assert.deepEqual(areas[1].links, { left: "navigation.left", top: "navigation.bottom", right: "navigation.right" });
  const dividers = linesOf(areas, size, { source: ({ id, trailing }, axis) => sideSource(areas.find((part) => part.id === id), axis, trailing) });
  const [vertical, horizontal] = dividers;
  assert.equal(vertical.axis, "x");
  assert.deepEqual([vertical.start, vertical.end], [0, 600]);
  assert.equal(horizontal.axis, "y");
  const move = drag(areas, vertical, 40, () => 100, { size, push: false });
  assert.deepEqual(move.panels.map(({ y, w, h }) => [y, w, h]), [[0, 280, 360], [360, 280, 240]]);
});

test("forcing one group past its minimum keeps its linked neighbours at the same edge", () => {
  const areas = inferAreaLinks([area("navigation", 0, 0, 160, 360), area("details", 0, 360, 160, 240)], size);
  const source = ({ id, trailing }, axis) => sideSource(areas.find((part) => part.id === id), axis, trailing);
  const grab = edgeGrab(areas, size, "navigation", "x", true, source);
  assert.equal(grab.edges.length, 2);
  const move = drag(areas, grab, -122, (panel) => panel.id === "navigation" ? 38 : 160, { size, push: false });
  assert.equal(Math.abs(move.applied), 0);
  assert.deepEqual(move.panels.map(({ w }) => w), [160, 160]);
});

test("a T junction has one linked class on each axis", () => {
  const areas = updateAreaLinks([], [area("a", 0, 0, 400, 600), area("b", 400, 0, 400, 240), area("c", 400, 240, 400, 360)]);
  assert.deepEqual(areas.map(({ links }) => links), [{}, { left: "a.right" }, { left: "a.right", top: "b.bottom" }]);
  const [x, y] = linesOf(areas, size, { source: ({ id, trailing }, axis) => sideSource(areas.find((part) => part.id === id), axis, trailing) });
  const first = drag(areas, x, 30, () => 100, { size, push: false });
  const second = drag(first.panels, y, -20, () => 100, { size, push: false });
  const moved = updateAreaLinks(areas, second.panels);
  assert.deepEqual(moved.map(areaSides), [
    { left: 0, top: 0, right: 430, bottom: 600 },
    { left: 430, top: 0, right: 800, bottom: 220 },
    { left: 430, top: 220, right: 800, bottom: 600 },
  ]);
  assert.deepEqual(moved.map(({ links }) => links), areas.map(({ links }) => links));
});

test("matching coordinates only become a link when a new contact is made", () => {
  const a = area("a", 0, 0, 400, 300);
  const b = area("b", 400, 0, 300, 300);
  assert.deepEqual(updateAreaLinks([a, b], [a, b]).map(({ links }) => links), [{}, {}]);
  const joined = updateAreaLinks([a, { ...b, x: 410 }], [a, b]);
  assert.deepEqual(joined[1].links, { left: "a.right" });
  const torn = updateAreaLinks(joined, [a, { ...b, x: 420, w: 280 }]);
  assert.deepEqual(torn[1].links, {});
});

test("a deliberate push joins an existing contact only along the grabbed edge", () => {
  const groups = [area("a", 0, 0, 400, 300), area("b", 400, 0, 400, 300),
    area("c", 0, 300, 400, 300), area("d", 400, 300, 400, 300)];
  const joined = updateAreaLinks(groups, groups, true, ["a.right"]);
  assert.deepEqual(joined.map(({ links }) => links), [{}, { left: "a.right" }, {}, {}]);
  assert.deepEqual(updateAreaLinks(groups, groups, false, ["a.right"]).map(({ links }) => links), [{}, {}, {}, {}]);
});

test("deleting a source leaves its surviving sides linked to each other", () => {
  const a = area("a", 0, 0, 400, 600);
  const b = area("b", 400, 0, 400, 240, { left: "a.right" });
  const c = area("c", 400, 240, 400, 360, { left: "a.right" });
  const remaining = updateAreaLinks([a, b, c], [b, c]);
  assert.deepEqual(remaining.map(({ links }) => links), [{}, { left: "b.left" }]);
});
