import assert from "node:assert/strict";
import { test } from "node:test";
import { areaSides, inferAreaLinks, sideOf, sideSource, updateAreaLinks } from "../packages/panes/src/index.ts";
import { drag, edgeGrab, linesOf, snap } from "../packages/panes/src/index.ts";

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

test("releasing an already aligned divider joins its contacts on the grabbed axis", () => {
  const groups = [area("a", 0, 0, 400, 300), area("b", 400, 0, 400, 300),
    area("c", 0, 300, 400, 300), area("d", 400, 300, 400, 300)];
  const joined = updateAreaLinks(groups, groups, true, ["a.right"]);
  assert.deepEqual(joined.map(({ links }) => links), [{}, { left: "a.right" }, { right: "a.right" }, { left: "a.right" }]);
  assert.deepEqual(updateAreaLinks(groups, groups, false, ["a.right"]).map(({ links }) => links), [{}, {}, {}, {}]);
});

test("deleting a source leaves its surviving sides linked to each other", () => {
  const a = area("a", 0, 0, 400, 600);
  const b = area("b", 400, 0, 400, 240, { left: "a.right" });
  const c = area("c", 400, 240, 400, 360, { left: "a.right" });
  const remaining = updateAreaLinks([a, b, c], [b, c]);
  assert.deepEqual(remaining.map(({ links }) => links), [{}, { left: "b.left" }]);
});

test("stacked panels join their outer edge when a dragged corner closes the step", () => {
  const above = area("above", 0, 0, 300, 300);
  const below = area("below", 0, 300, 310, 300, { top: "above.bottom" });
  const base = [above, below];
  const grab = edgeGrab(base, size, "above", "x", true);
  const moved = drag(base, grab, 4, () => 100, { size, push: false });
  const correction = snap(moved.panels, grab, moved.applied, 8, { size });
  assert.equal(correction, 6);
  const aligned = drag(base, grab, moved.applied + correction, () => 100, { size, push: false });
  const joined = updateAreaLinks(base, aligned.panels);
  assert.equal(joined[1].links.right, "above.right");
  const divider = linesOf(joined, size, { source: ({ id, trailing }, axis) =>
    sideSource(joined.find((part) => part.id === id), axis, trailing) }).find(({ axis }) => axis === "x");
  assert.equal(divider.edges.length, 2);
  assert.deepEqual(drag(joined, divider, 20, () => 100, { size, push: false }).panels.map(({ w }) => w), [330, 330]);
});

test("aligning two runs links every junction with two to four panels in either axis", () => {
  const columns = [
    [area("upperLeft", 0, 0, 261, 191), area("lowerLeft", 0, 191, 261, 409)],
    [area("upperRight", 261, 0, 539, 198), area("lowerRight", 261, 198, 539, 402)],
  ];
  const sourceOf = (areas) => ({ id, trailing }, axis) =>
    sideSource(areas.find((part) => part.id === id), axis, trailing);
  for (const axis of ["x", "y"]) {
    const extent = axis === "y" ? size : { width: size.height, height: size.width };
    const options = { size: extent, push: false };
    for (const leftMask of [1, 2, 3]) for (const rightMask of [1, 2, 3]) {
      const [left, right] = columns.map((column, i) => column.filter((_, row) =>
        ([leftMask, rightMask][i] & (1 << row)) !== 0));
      const fixture = [...left, ...right].map((panel) => axis === "y" ? panel :
        { ...panel, x: panel.y, y: panel.x, w: panel.h, h: panel.w });
      const base = inferAreaLinks(fixture, extent);
      for (const [start, delta, target] of [[left[0], 1, 198], [right[0], -1, 191]]) {
        const trailing = start.id.startsWith("upper");
        const grab = edgeGrab(base, extent, start.id, axis, trailing, sourceOf(base));
        const staged = drag(base, grab, delta, () => 100, options);
        assert.equal(staged.applied, delta);
        assert.equal(snap(staged.panels, grab, staged.applied, 8, options), delta * 6);
        const aligned = drag(base, grab, delta * 7, () => 100, options);
        const joined = updateAreaLinks(base, aligned.panels);
        const common = edgeGrab(joined, extent, start.id, axis, trailing, sourceOf(joined));
        assert.equal(common.edges.length, fixture.length);
        const moved = drag(joined, common, 20, () => 100, options).panels;
        for (const { id, trailing } of common.edges)
          assert.equal(areaSides(moved.find((panel) => panel.id === id))[sideOf(axis, trailing)], target + 20);
      }
    }
  }
});
