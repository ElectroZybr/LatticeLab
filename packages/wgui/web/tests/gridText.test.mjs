import assert from "node:assert";
import { test } from "node:test";
import { encodeGrid, decodeGrid, encodeWindow, decodeWindow } from "../src/gridText.js";
test("the grid text survives a round trip", () => {
const leaf = (id, views, activeView, size) => ({ type: "leaf", size, data: { id, views, activeView } });
const grid = { width: 1200, height: 769, orientation: "VERTICAL", root: { type: "branch", size: 1200, data: [
  { type: "branch", size: 384, data: [ leaf("1", ["tree-1"], "tree-1", 320), leaf("2", ["background-hole"], "background-hole", 880) ] },
  { type: "branch", size: 385, data: [ leaf("3", ["a-1", "b-2"], "b-2", 600), { type: "leaf", size: 0, visible: false, data: { id: "7", views: [] } }, leaf("4", ["c-3"], "c-3", 600) ] },
] } };
const text = encodeGrid(grid, { "1": { tabs: "rail", side: "left" }, "4": { tabs: "rail", side: "right" }, "3": { tabs: "segments" } });
const back = decodeGrid(text);
assert.equal(encodeGrid(back.grid, back.styles), text.replace("~7", "~7"));
assert.equal(back.grid.orientation, "VERTICAL"); assert.equal(back.grid.width, 1200);
assert.deepEqual(back.grid.root.data[0].data[0].data.views, ["tree-1"]);
assert.deepEqual(back.grid.root.data[1].data[0].data.activeView, "b-2");
assert.equal(back.styles[back.grid.root.data[1].data[2].data.id].side, "right");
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
