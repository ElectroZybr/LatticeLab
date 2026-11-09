import assert from "node:assert";
import { test } from "node:test";
import { encodeGrid, decodeGrid, encodeWindow, decodeWindow, placeBetween, placeOf } from "../src/gridText.js";
test("the grid text survives a round trip", () => {
const leaf = (id, views, activeView, size) => ({ type: "leaf", size, data: { id, views, activeView } });
const grid = { width: 1200, height: 769, orientation: "VERTICAL", root: { type: "branch", size: 1200, data: [
  { type: "branch", size: 384, data: [ leaf("1", ["tree-1"], "tree-1", 320), leaf("2", ["background-hole"], "background-hole", 880) ] },
  { type: "branch", size: 385, data: [ leaf("3", ["a-1", "b-2"], "b-2", 600), { type: "leaf", size: 0, visible: false, data: { id: "7", views: [] } }, leaf("4", ["c-3"], "c-3", 600) ] },
] } };
const text = encodeGrid(grid, { "1": { tabs: "icons", edge: "left" }, "4": { tabs: "icons", edge: "right" }, "3": { tabs: "segments", edge: "top" } });
const back = decodeGrid(text);
assert.equal(encodeGrid(back.grid, back.styles), text.replace("~7", "~7"));
assert.equal(back.grid.orientation, "VERTICAL"); assert.equal(back.grid.width, 1200);
assert.deepEqual(back.grid.root.data[0].data[0].data.views, ["tree-1"]);
assert.deepEqual(back.grid.root.data[1].data[0].data.activeView, "b-2");
assert.equal(back.styles[back.grid.root.data[1].data[2].data.id].edge, "right");
assert.equal(back.grid.root.data[1].data[1].visible, false);
assert.deepEqual(back.views, ["tree-1", "background-hole", "a-1", "b-2", "c-3"]);
const single = encodeWindow({ data: { id: "9", views: ["x-1", "y-2"], activeView: "x-1" } }, { "9": { tabs: "title" } });
const w = decodeWindow(single);
assert.deepEqual(w.data.views, ["x-1", "y-2"]); assert.equal(w.data.activeView, "x-1"); assert.equal(Object.values(w.styles)[0].tabs, "title");
for (const bad of ["", "12 v[a]", "1x1 v[a", "1x1 a", "1x1 v[a] b"]) assert.throws(() => decodeGrid(bad), undefined, bad);
});

test("a new group does not take the id of a return place", () => {
  const { grid } = decodeGrid("100x100 v[a-1:50 ~g0:0 b-2:50]");
  const ids = grid.root.data.map((node) => node.data.id);
  assert.equal(new Set(ids).size, 3);
  assert.equal(ids[1], "g0");
});

test("a collapsed group keeps the size and the tabs to return to", () => {
  const text = "1000x700 h[a-1@icons:38!320 b-2@icons/right:38!280,title hole:924]";
  const { grid, styles } = decodeGrid(text);
  assert.equal(encodeGrid(grid, styles), text);
  const [a, b] = grid.root.data;
  assert.equal(a.size, 38);
  assert.deepEqual(styles[a.data.id].collapsed, { size: 320, before: undefined });
  assert.equal(styles[b.data.id].collapsed.before.tabs, "title");
});

test("a group is placed by the split that holds it", () => {
  const { grid } = decodeGrid("100x100 h[v[a-1:50 b-2:50]:50 c-3:50]");
  const [column, c] = grid.root.data;
  assert.deepEqual(placeOf(grid, column.data[0].data.id), { letter: "v", last: false, hasSplit: false, neighbours: [column.data[1].data.id] });
  assert.deepEqual(placeOf(grid, column.data[1].data.id), { letter: "v", last: true, hasSplit: false, neighbours: [column.data[0].data.id] });
  assert.deepEqual(placeOf(grid, c.data.id), { letter: "h", last: true, hasSplit: true, neighbours: [] });
  assert.equal(placeOf(decodeGrid("100x100 h[a-1]").grid, "g0"), null);
});

test("the tab style names a kind and an edge, and old names still read", () => {
  const styleOf = (text) => Object.values(decodeGrid(`100x100 h[a-1${text}:50 b-2:50]`).styles)[0];
  assert.deepEqual(styleOf("@standard/left"), { tabs: "standard", edge: "left" });
  assert.deepEqual(styleOf("@icons/top"), { tabs: "icons", edge: "top" });
  assert.deepEqual(styleOf("@rail"), { tabs: "icons", edge: "left" });
  assert.deepEqual(styleOf("@rail-right"), { tabs: "icons", edge: "right" });
  const { grid, styles } = decodeGrid("100x100 h[a-1@title/bottom:50 b-2@icons:50]");
  assert.equal(encodeGrid(grid, styles), "100x100 h[a-1@title/bottom:50 b-2@icons:50]");
});

test("each window has its own place for the background", () => {
  const { views } = decodeGrid("100x100 h[hole:50 a-1:50]", { next: 0, styles: {}, holeId: "background-hole-popout-1" });
  assert.equal(views[0], "background-hole-popout-1-1");
  const { grid, styles } = decodeGrid("100x100 h[hole:50 a-1:50]", { next: 0, styles: {}, holeId: "background-hole-popout-1" });
  assert.equal(encodeGrid(grid, styles), "100x100 h[hole:50 a-1:50]");
});

test("a place between neighbours is found across the tree", () => {
  const { grid } = decodeGrid("100x100 h[v[a-1:50 b-2:50]:50 v[c-3:50 d-4:50]:50]");
  const [left, right] = grid.root.data;
  assert.deepEqual(placeBetween(grid, left.data[0].data.id, right.data[1].data.id), [1]);
  assert.deepEqual(placeBetween(grid, left.data[0].data.id, left.data[1].data.id), [0, 1]);
  assert.equal(placeBetween(grid, right.data[0].data.id, left.data[0].data.id), null);
});
