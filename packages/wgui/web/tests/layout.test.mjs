import assert from "node:assert/strict";
import { test } from "node:test";
import { fillGroupBoxes, layoutGrid, layoutRects, layoutWindows, presetBoxes, sideBox } from "../src/layout.js";

const panel = (name, group) => ({ name, group });
const group = (group, weight = 1, tabs) => ({ group, weight, tabs });
const split = (axis, children, weight = 1) => ({ axis, children, weight });

test("a group's panels follow it between windows, which open only when occupied", () => {
  const mainAreas = [group("navigation", 2), { background: true, weight: 7 }];
  const details = group("details", 3, "title");
  const primary = { name: "main", root: split("columns", mainAreas) };
  const single = [{ ...primary, root: split("columns", [...mainAreas, details]) }];
  const dual = [primary, {
    name: "aux", monitor: "secondary", root: split("rows", [details, group("tools")]),
  }];
  const tree = panel("tree-1", "navigation");
  const inspector = panel("inspector-2", "details");
  const placements = new Map();
  assert.deepEqual(layoutWindows({ windows: dual }, [tree], placements).map(({ name }) => name), ["main"]);
  assert.deepEqual(placements.get("aux").get("tools"), []);
  for (const [windows, windowName] of [[single, "main"], [dual, "aux"], [single, "main"]]) {
    const result = layoutWindows({ windows }, [tree, inspector]);
    const owner = result.find(({ root }) => layoutRects(root, 1200, 800).some(({ views, tabs }) => views.includes(inspector.name) && tabs === "title"));
    assert.equal(owner.name, windowName);
  }
});

test("unused areas release their share and nested parallel splits keep exact pixel boundaries", () => {
  const windows = [{
    name: "main",
    root: split("rows", [group("missing", 10), group("top"), split("rows", [group("middle", 2), group("bottom")], 3)]),
  }];
  const [{ root }] = layoutWindows({ windows }, [panel("a", "top"), panel("b", "middle"), panel("c", "bottom")]);
  const rectangles = layoutRects(root, 701, 403);
  assert.deepEqual(rectangles.map(({ y, h }) => [y, h]), [[0, 101], [101, 201], [302, 101]]);
  const grid = layoutGrid(root, 701, 403, ({ views }) => views);
  assert.equal(grid.orientation, "VERTICAL");
  assert.deepEqual(grid.root.data.map(({ type, size, data }) => [type, size, ...data]), [
    ["leaf", 101, "a"], ["leaf", 201, "b"], ["leaf", 101, "c"],
  ]);
});

test("groups outside the preset remain accessible in the main window", () => {
  const windows = [{ name: "main", root: group("navigation") }];
  const placements = new Map();
  const [{ root }] = layoutWindows({ windows }, [panel("a", "custom")], placements);
  assert.deepEqual(root.views, ["a"]);
  assert.deepEqual(placements.get("main").get("navigation"), []);
  assert.deepEqual(placements.get("main").get("custom"), ["a"]);
});

test("a newly occupied group can use the preset without moving saved neighbours", () => {
  const existing = { id: "navigation", left: 0, top: 0, right: 0.25, bottom: 1, views: ["tree"] };
  const incoming = { id: "activity", left: 0, top: 0, right: 0, bottom: 0, views: ["inspector"] };
  const suggestion = { id: "activity", x: 200, y: 540, w: 600, h: 180 };
  const boxes = fillGroupBoxes([existing, incoming], [suggestion], 800, 720);
  assert.deepEqual(boxes.map(({ x, y, w, h }) => [x, y, w, h]), [[0, 0, 200, 720], [200, 540, 600, 180]]);
  assert.equal(sideBox({ left: 0.8, top: 0, right: 1.4, bottom: 1 }, 800, 720), null);
});

test("group rectangles keep their proportions at a different window size", () => {
  const saved = [
    { id: "nav", left: 0, top: 0, right: 0.4, bottom: 1 },
    { id: "upper", left: 0.4, top: 0, right: 1, bottom: 0.25 },
    { id: "lower", left: 0.4, top: 0.25, right: 1, bottom: 1 },
  ];
  const restored = fillGroupBoxes(saved, [], 800, 600);
  assert.deepEqual(restored.map(({ id, x, y, w, h }) => [id, x, y, w, h]), [
    ["nav", 0, 0, 320, 600], ["upper", 320, 0, 480, 150], ["lower", 320, 150, 480, 450],
  ]);
});

test("a rectangle preset keeps a tiling with no full-width or full-height split", () => {
  const rects = [
    { group: "north", left: 0, top: 0, right: 0.75, bottom: 0.25 },
    { group: "east", left: 0.75, top: 0, right: 1, bottom: 0.75 },
    { group: "south", left: 0.25, top: 0.75, right: 1, bottom: 1 },
    { group: "west", left: 0, top: 0.25, right: 0.25, bottom: 1 },
  ];
  const occupants = rects.map(({ group }) => panel(group, group));
  const [window] = layoutWindows({ windows: [{ name: "main", rects }] }, occupants);
  const boxes = presetBoxes(window, 800, 600);
  assert.deepEqual(boxes.map(({ x, y, w, h }) => [x, y, w, h]), [
    [0, 0, 600, 150], [600, 0, 200, 450], [200, 450, 600, 150], [0, 150, 200, 450],
  ]);
});
