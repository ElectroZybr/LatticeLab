import assert from "node:assert";
import { test } from "node:test";
import { drag, edgeGrab, fitAreas, grabAt, linesOf, removeArea, scaleAreas, snap, splitArea, tearsOf, withEmpties } from "../packages/panes/src/index.ts";
import { sideSource, updateAreaLinks } from "../packages/panes/src/index.ts";

const minimum = (area) => (area.group === null ? 0 : 100);
const size = { width: 1000, height: 800 };
let next = 0;
const newId = () => `n${++next}`;
const byId = (areas, id) => areas.find((area) => area.id === id);
const box = ({ x, y, w, h }) => [x, y, w, h];
// Panels and empty places cover the window without gaps or overlaps.
const tiles = (areas, width, height) => {
  assert.equal(areas.reduce((sum, a) => sum + a.w * a.h, 0), width * height);
  for (const a of areas) for (const b of areas) if (a !== b) assert.ok(a.x + a.w <= b.x || b.x + b.w <= a.x || a.y + a.h <= b.y || b.y + b.h <= a.y, `${a.id} overlaps ${b.id}`);
};
const settle = (panels, at = size) => withEmpties(panels, at, newId);
const move = (areas, grab, delta, options = {}) => drag(areas, grab, delta, minimum, { size, ...options });

const cross = () => [
  { id: "A", x: 0, y: 0, w: 500, h: 400, group: "A" },
  { id: "D", x: 500, y: 0, w: 500, h: 400, group: "D" },
  { id: "B", x: 0, y: 400, w: 500, h: 400, group: "B" },
  { id: "C", x: 500, y: 400, w: 500, h: 400, group: "C" },
];
// A panel along the whole left; on the right an empty place above a panel.
const besideEmpty = () => [
  { id: "L", x: 0, y: 0, w: 300, h: 800, group: "L" },
  { id: "R", x: 300, y: 500, w: 700, h: 300, group: "R" },
];

test("empty places fill what the panels leave free", () => {
  const areas = settle(besideEmpty());
  tiles(areas, 1000, 800);
  assert.deepEqual(areas.filter((area) => area.group === null).map(box), [[300, 0, 700, 500]]);
});

test("a plain drag at a cross follows the stored links", () => {
  const source = ({ id }) => ["A", "D"].includes(id) ? "upper" : "lower";
  const grab = grabAt(cross(), size, "x", 500, 100, "line", undefined, source);
  assert.deepEqual(grab.edges.map((edge) => edge.id).sort(), ["A", "D"]);
  const { panels, applied } = move(cross(), grab, 60);
  assert.equal(applied, 60);
  assert.equal(byId(panels, "A").w, 560);
  assert.equal(byId(panels, "B").w, 500);
  tiles(settle(panels), 1000, 800);
});

test("geometric lines extend across coincident endpoints", () => {
  const stacked = [
    { id: "T", x: 0, y: 0, w: 300, h: 400, group: "T" },
    { id: "B", x: 0, y: 400, w: 300, h: 400, group: "B" },
  ];
  const line = grabAt(stacked, size, "x", 300, 100);
  assert.deepEqual([line.start, line.end, line.edges.length], [0, 800, 2]);
  assert.equal(grabAt(cross(), size, "x", 500, 100).end, 800);
});

test("Shift takes the line through the cross", () => {
  const source = ({ id }) => ["A", "D"].includes(id) ? "upper" : "lower";
  const { panels } = move(cross(), grabAt(cross(), size, "x", 500, 100, "through", undefined, source), 60);
  assert.equal(byId(panels, "B").w, 560);
});

test("the drag stops at a minimum and names it", () => {
  const { applied, blocker } = move(cross(), grabAt(cross(), size, "x", 500, 100), 450);
  assert.equal(applied, 400);
  assert.equal(blocker.id, "D");
});

test("Ctrl takes only the panels at the cursor: beside free space the whole edge, between two their joint", () => {
  const [joint, edge] = tearsOf(besideEmpty(), size).filter((tear) => tear.axis === "x").reverse();
  assert.deepEqual([joint.start, joint.end, joint.edges.length], [500, 800, 2]);
  assert.deepEqual([edge.start, edge.end, edge.edges.length], [0, 800, 1]);
});

test("two panels part either way from the same press: the one going back moves", () => {
  const grab = grabAt(besideEmpty(), size, "x", 300, 650, "tear");
  const right = move(besideEmpty(), grab, 50);
  assert.deepEqual([byId(right.panels, "L").w, byId(right.panels, "R").x], [300, 350]);
  const left = move(besideEmpty(), grab, -50);
  assert.deepEqual([byId(left.panels, "L").w, byId(left.panels, "R").x], [250, 300]);
  tiles(settle(left.panels), 1000, 800);
});

test("a panel beside free space tears both ways", () => {
  const grab = grabAt(besideEmpty(), size, "x", 300, 100, "tear");
  assert.equal(move(besideEmpty(), grab, 80).applied, 80);
  assert.equal(move(besideEmpty(), grab, -80).applied, -80);
});

test("free space never stops an edge: it shrinks a panel past its neighbour", () => {
  // The upper panel is wider than the lower one; a thin empty strip lies under its edge.
  const panels = [
    { id: "T", x: 0, y: 0, w: 308, h: 392, group: "T" },
    { id: "B", x: 0, y: 392, w: 268, h: 408, group: "B" },
  ];
  const { panels: moved, applied } = move(panels, grabAt(panels, size, "x", 308, 100), -200);
  assert.equal(applied, -200);
  assert.equal(byId(moved, "T").w, 108);
  tiles(settle(moved), 1000, 800);
});

test("a growing panel crosses free space, then pushes the panel in its way down to its minimum", () => {
  const panels = [
    { id: "L", x: 0, y: 0, w: 300, h: 800, group: "L" },
    { id: "R", x: 600, y: 0, w: 400, h: 800, group: "R" },
  ];
  const grab = grabAt(panels, size, "x", 300, 100);
  assert.equal(grab.edges.length, 1, "an edge facing free space stands alone");
  const near = move(panels, grab, 200);
  assert.equal(byId(near.panels, "R").x, 600);
  const far = move(panels, grab, 500);
  assert.deepEqual([byId(far.panels, "L").w, byId(far.panels, "R").x, byId(far.panels, "R").w], [800, 800, 200]);
  const wall = move(panels, grab, 900);
  assert.deepEqual([wall.applied, wall.blocker.id], [600, "R"]);
});

test("a rigid panel holds its edge", () => {
  const rigid = (area) => area.id === "D";
  assert.equal(move(cross(), grabAt(cross(), size, "x", 500, 100), 60, { rigid }).applied, 0);
});

test("letting go near a panel joins it; a torn piece does not go back", () => {
  const panels = [
    { id: "L", x: 0, y: 0, w: 300, h: 800, group: "L" },
    { id: "R", x: 306, y: 0, w: 694, h: 800, group: "R" },
  ];
  const grab = grabAt(panels, size, "x", 300, 100);
  assert.equal(snap(panels, grab, 0, 8, { size }), 6);
  const torn = grabAt(cross(), size, "x", 500, 100, "tear");
  const pulled = move(cross(), torn, 5);
  assert.equal(snap(panels, grab, 0, 6), 6);
  assert.equal(snap(panels, grab, 0, 5), 0);
  assert.equal(snap(panels, grab, 0, 0), 0);
  assert.equal(snap(panels, grab, 0, 8, { max: 304 }), 0);
  assert.equal(snap(pulled.panels, torn, 5, 8, { from: torn.pos }), 0);
});

test("release snaps a reachable side to any window border within the threshold", () => {
  const panels = [{ id: "P", name: "P", x: 20, y: 20, w: 940, h: 750, group: "P" }];
  for (const [axis, trailing, border] of [["x", false, 0], ["x", true, size.width], ["y", false, 0], ["y", true, size.height]]) {
    const grab = edgeGrab(panels, size, "P", axis, trailing);
    const direction = trailing ? 1 : -1;
    const release = (gap) => move(panels, grab, border - grab.pos - direction * gap, { push: false });
    const near = release(6);
    const far = release(9);
    assert.equal(grab.pos + near.applied, border - direction * 6);
    assert.equal(snap(far.panels, grab, far.applied, 8, { size }), 0);
    assert.equal(snap(near.panels, grab, near.applied, 0, { size }), 0);
    const blocked = trailing ? { max: border - 1 } : { min: 1 };
    assert.equal(snap(near.panels, grab, near.applied, 8, { size, ...blocked }), 0);
    const offset = snap(near.panels, grab, near.applied, 8, { size });
    assert.equal(offset, direction * 6);
    assert.equal(snap(near.panels, grab, near.applied, 6, { size }), offset);
    const snapped = move(panels, grab, near.applied + offset, { push: false });
    assert.equal(grab.pos + snapped.applied, border);
    assert.deepEqual(updateAreaLinks(panels, snapped.panels)[0].links, {});
  }
});

test("a facing panel before the window border stops the snap at the panel", () => {
  const panels = [
    { id: "L", name: "L", x: 0, y: 0, w: 994, h: 800, group: "L" },
    { id: "R", name: "R", x: 997, y: 0, w: 3, h: 800, group: "R" },
  ];
  const grab = edgeGrab(panels, size, "L", "x", true);
  const max = grab.pos + move(panels, grab, size.width, { push: false }).applied;
  assert.equal(snap(panels, grab, 0, 8, { size, max }), 3);
  const contact = move(panels, grab, 3, { push: false });
  assert.equal(snap(contact.panels, grab, contact.applied, 8, { size, max }), 0);
  assert.equal(byId(updateAreaLinks(panels, contact.panels), "R").links.left, "L.right");
});

test("contact holds the neighbor until release, then the linked sides move together to their minimum", () => {
  const panels = [
    { id: "L", name: "L", x: 0, y: 0, w: 300, h: 800, group: "L" },
    { id: "R", name: "R", x: 600, y: 0, w: 400, h: 800, group: "R" },
  ];
  const grab = grabAt(panels, size, "x", 300, 100);
  const contact = move(panels, grab, 500, { push: false });
  assert.equal(contact.applied, 300);
  assert.equal(contact.blocker, null, "contact cannot fold a neighboring panel");
  assert.deepEqual(box(byId(contact.panels, "R")), box(panels[1]));
  assert.equal(snap(contact.panels, grab, contact.applied, 0), 0);
  const joined = updateAreaLinks(panels, contact.panels);
  assert.equal(byId(joined, "R").links.left, "L.right");

  const source = (edge, axis) => sideSource(byId(joined, edge.id), axis, edge.trailing);
  const common = grabAt(joined, size, "x", 600, 100, "line", () => false, source);
  const moved = move(joined, common, 500, { push: false });
  assert.deepEqual([byId(moved.panels, "L").w, byId(moved.panels, "R").x, byId(moved.panels, "R").w], [900, 900, 100]);
  assert.equal(moved.blocker.id, "R");
});

test("release snaps end to end but leaves separated spans independent", () => {
  const panels = [
    { id: "L", x: 0, y: 0, w: 300, h: 400, group: "L" },
    { id: "R", x: 306, y: 400, w: 694, h: 400, group: "R" },
  ];
  const grab = grabAt(panels, size, "x", 300, 100);
  assert.equal(snap(panels, grab, 0, 8), 6);
  assert.equal(snap([panels[0], { ...panels[1], y: 401, h: 399 }], grab, 0, 8), 0);
});

test("an edge with what it faces within its side: they follow it", () => {
  const grab = edgeGrab(besideEmpty(), size, "L", "x", true);
  assert.deepEqual(grab.edges.map((edge) => edge.id).sort(), ["L", "R"]);
  assert.equal(edgeGrab(besideEmpty(), size, "L", "x", false), null, "the border of the window");
});

test("only panel edges are handles, not the window border", () => {
  assert.deepEqual(linesOf(besideEmpty(), size).map(({ axis, pos, start, end }) => [axis, pos, start, end]).sort(), [["x", 300, 0, 800], ["y", 500, 300, 1000]]);
});

test("an area goes to the neighbours covering its side", () => {
  const areas = removeArea(cross(), "D");
  assert.equal(byId(areas, "A").w, 1000);
  tiles(areas, 1000, 800);
});

test("a split keeps tiling", () => {
  const areas = splitArea([{ id: "w", x: 0, y: 0, w: 1000, h: 800, group: null }], "w", "left", 300, { id: "t", group: "t" });
  assert.deepEqual(box(byId(areas, "t")), [0, 0, 300, 800]);
  assert.deepEqual(box(byId(areas, "w")), [300, 0, 700, 800]);
});

test("scaling keeps areas meeting", () => {
  const areas = scaleAreas(settle(besideEmpty()), size, { width: 777, height: 613 });
  tiles(areas, 777, 613);
});

test("a window size change keeps folded strips, minimums and comes back exactly", () => {
  const rigid = (area, axis) => area.id === "t" && axis === "x";
  const panels = [
    { id: "t", x: 0, y: 0, w: 38, h: 800, group: "t" },
    { id: "r", x: 800, y: 0, w: 400, h: 800, group: "r" },
  ];
  const from = { width: 1200, height: 800 };
  const small = fitAreas(panels, from, { width: 500, height: 500 }, minimum, rigid);
  tiles(settle(small, { width: 500, height: 500 }), 500, 500);
  assert.equal(byId(small, "t").w, 38);
  assert.ok(byId(small, "r").w >= 100);
  assert.deepEqual(fitAreas(panels, from, from, minimum, rigid).map(box), panels.map(box));
  const pressed = fitAreas([{ id: "a", x: 0, y: 0, w: 50, h: 100, group: "a" }, { id: "b", x: 50, y: 0, w: 950, h: 100, group: "b" }], { width: 1000, height: 100 }, { width: 400, height: 100 }, minimum, () => false);
  assert.equal(byId(pressed, "a").w, 100);
  tiles(pressed, 400, 100);
});

test("a corner moves both lines", () => {
  const panels = [
    { id: "l", x: 0, y: 0, w: 400, h: 800, group: "l" },
    { id: "t", x: 400, y: 0, w: 600, h: 400, group: "t" },
    { id: "b", x: 400, y: 400, w: 600, h: 400, group: "b" },
  ];
  const lines = linesOf(panels, size);
  const x = lines.find((line) => line.axis === "x");
  const y = lines.find((line) => line.axis === "y");
  const first = move(panels, x, 100);
  const second = move(first.panels, y, 50);
  assert.deepEqual(box(byId(second.panels, "l")), [0, 0, 500, 800]);
  assert.deepEqual(box(byId(second.panels, "t")), [500, 0, 500, 450]);
  tiles(settle(second.panels), 1000, 800);
});
