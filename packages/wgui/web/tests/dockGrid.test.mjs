import assert from "node:assert/strict";
import { test } from "node:test";
import { placeBetween, placeOf } from "../src/dockGrid.js";

const leaf = (id) => ({ type: "leaf", size: 50, data: { id, views: [id] } });
const branch = (...data) => ({ type: "branch", size: 50, data });
const grid = (...children) => ({ orientation: "HORIZONTAL", root: branch(...children) });

test("a group is placed by the split that holds it", () => {
  const layout = grid(branch(leaf("a"), leaf("b")), leaf("c"));
  assert.deepEqual(placeOf(layout, "a"), { letter: "v", last: false, hasSplit: false, neighbours: ["b"] });
  assert.deepEqual(placeOf(layout, "b"), { letter: "v", last: true, hasSplit: false, neighbours: ["a"] });
  assert.deepEqual(placeOf(layout, "c"), { letter: "h", last: true, hasSplit: true, neighbours: [] });
  assert.equal(placeOf(grid(leaf("a")), "a"), null);
});

test("a place between neighbours is found across the tree", () => {
  const layout = grid(branch(leaf("a"), leaf("b")), branch(leaf("c"), leaf("d")));
  assert.deepEqual(placeBetween(layout, "a", "d"), [1]);
  assert.deepEqual(placeBetween(layout, "a", "b"), [0, 1]);
  assert.equal(placeBetween(layout, "c", "a"), null);
});
