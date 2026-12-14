import assert from "node:assert/strict";
import { test } from "node:test";
import { computeDropZone, createStage } from "../src/index.ts";

test("stage adopts group rectangles, computes normalized geometry, and keeps links on fit", () => {
  const stage = createStage({ minimumWidth: 160, minimumHeight: 100 });
  stage.adopt(
    [
      { id: "nav", x: 0, y: 0, w: 200, h: 600 },
      { id: "main", x: 200, y: 0, w: 600, h: 600 },
    ],
    { size: { width: 800, height: 600 }, inferLinks: true },
  );

  const geom = stage.geometry();
  assert.equal(geom.length, 2);
  assert.deepEqual(geom[0], {
    id: "nav",
    left: 0,
    top: 0,
    right: 0.25,
    bottom: 1,
    links: {},
    collapsed: undefined,
  });
  assert.equal(geom[1]?.links?.left, "nav.right");

  const changed = stage.resized(1000, 500);
  assert.equal(changed, true);
  const after = stage.getSnapshot().visibleAreas.filter((a) => a.group !== null);
  assert.deepEqual(
    after.map((a) => [a.group, a.x, a.y, a.w, a.h]),
    [
      ["nav", 0, 0, 250, 500],
      ["main", 250, 0, 750, 500],
    ],
  );
});

test("stage handles group removal, splitGroup, shiftToHalf, and freePlace", () => {
  let changes = 0;
  const stage = createStage({
    minimumWidth: 160,
    minimumHeight: 100,
    onChange: () => {
      changes += 1;
    },
  });

  stage.adopt(
    [
      { id: "left", x: 0, y: 0, w: 300, h: 600 },
      { id: "right", x: 300, y: 0, w: 700, h: 600 },
    ],
    { size: { width: 1000, height: 600 }, inferLinks: true },
  );

  assert.equal(stage.removeGroup("left"), true);
  assert.equal(changes, 1);
  assert.deepEqual(
    stage.getSnapshot().visibleAreas.map((a) => [a.group, a.x, a.y, a.w, a.h]),
    [["right", 0, 0, 1000, 600]],
  );

  assert.equal(stage.shiftToHalf("right", "right"), true);
  assert.equal(changes, 2);
  const empty = stage.freePlace();
  assert.ok(empty);
  assert.deepEqual([empty.x, empty.w], [0, 500]);

  assert.equal(stage.splitGroup("right", "bottom", "tools"), true);
  assert.equal(changes, 3);
  const splitBoxes = stage
    .getSnapshot()
    .visibleAreas.filter((a) => a.group !== null)
    .map((a) => [a.group, a.y, a.h]);
  assert.deepEqual(splitBoxes, [
    ["right", 0, 300],
    ["tools", 300, 300],
  ]);
});

test("computeDropZone divides edges (outer 25%) and center", () => {
  const rect = { left: 100, top: 50, width: 400, height: 200 };
  assert.equal(computeDropZone(rect, 300, 150), "center");
  assert.equal(computeDropZone(rect, 110, 150), "left");
  assert.equal(computeDropZone(rect, 490, 150), "right");
  assert.equal(computeDropZone(rect, 300, 60), "top");
  assert.equal(computeDropZone(rect, 300, 240), "bottom");
});

test("stage normalizes legacy collapsed letter state and measures corner intersections", () => {
  const stage = createStage({ getStyle: () => ({ tabs: "icons", edge: "left" }) });
  stage.adopt(
    [
      { id: "a", x: 0, y: 0, w: 38, h: 600, collapsed: { letter: "h", size: 220 } },
      { id: "b", x: 38, y: 0, w: 462, h: 300 },
      { id: "c", x: 38, y: 300, w: 462, h: 300 },
    ],
    { size: { width: 500, height: 600 }, inferLinks: true },
  );
  const snap = stage.getSnapshot();
  assert.equal(snap.areas.find((a) => a.group === "a")?.collapsed?.axis, "x");
  assert.equal(snap.areas.find((a) => a.group === "a")?.collapsed?.trailing, true);
  assert.equal(snap.corners.length, 0);

  stage.adopt(
    [
      { id: "tl", x: 0, y: 0, w: 200, h: 300 },
      { id: "tr", x: 200, y: 0, w: 300, h: 300 },
      { id: "bl", x: 0, y: 300, w: 200, h: 300 },
      { id: "br", x: 200, y: 300, w: 300, h: 300 },
    ],
    { size: { width: 500, height: 600 }, inferLinks: true },
  );
  assert.equal(stage.getSnapshot().corners.length, 1);
});

test("stage exposes sliding and slidingMeta during animated fold and cleans them up when done", () => {
  const frames: Array<() => void> = [];
  let now = 0;
  const mockView = {
    performance: { now: () => now },
    matchMedia: () => ({ matches: false }),
    requestAnimationFrame: (cb: () => void) => {
      frames.push(cb);
      return frames.length;
    },
    cancelAnimationFrame: () => {},
  } as unknown as Window;

  const stage = createStage({
    minimumWidth: 160,
    minimumHeight: 100,
    getStyle: () => ({ tabs: "standard", edge: "top" }),
  });
  stage.adopt(
    [
      { id: "main", x: 0, y: 0, w: 800, h: 400 },
      { id: "activity", x: 0, y: 400, w: 800, h: 200 },
    ],
    { size: { width: 800, height: 600 }, inferLinks: true },
  );
  stage.adopt(
    [
      { id: "main", x: 0, y: 0, w: 800, h: 570 },
      { id: "activity", x: 0, y: 570, w: 800, h: 30, collapsed: { axis: "y", size: 200, trailing: false } },
    ],
    { size: { width: 800, height: 600 }, inferLinks: true, animateFolds: true, view: mockView },
  );

  const startSnap = stage.getSnapshot();
  assert.equal(startSnap.sliding.has("activity"), true);
  assert.deepEqual(startSnap.slidingMeta.get("activity"), { axis: "y", trailing: false, contentSize: 170 });

  now = 100;
  frames.shift()?.();
  const midSnap = stage.getSnapshot();
  assert.equal(midSnap.sliding.has("activity"), true);
  assert.deepEqual(midSnap.slidingMeta.get("activity"), { axis: "y", trailing: false, contentSize: 170 });

  now = 250;
  frames.shift()?.();
  const endSnap = stage.getSnapshot();
  assert.equal(endSnap.sliding.size, 0);
  assert.equal(endSnap.slidingMeta.size, 0);
});

test("toggleFold on a bottom-docked panel tries top boundary first so it stays docked to bottom", async () => {
  const calls: Array<{ op: string; fields: Record<string, unknown> }> = [];
  const stage = createStage({
    minimumWidth: 160,
    minimumHeight: 100,
    requestFold: async (op, fields) => {
      calls.push({ op, fields });
      return true;
    },
  });
  stage.adopt(
    [
      { id: "main", x: 0, y: 0, w: 800, h: 400 },
      { id: "activity", x: 0, y: 400, w: 800, h: 200 },
    ],
    { size: { width: 800, height: 600 }, inferLinks: true },
  );

  const folded = await stage.toggleFold("activity", { tabs: "standard", edge: "top" }, true);
  assert.equal(folded, true);
  assert.deepEqual(calls, [{ op: "toggleFold", fields: { group: "activity", side: "top" } }]);
});
