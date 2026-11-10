import assert from "node:assert";
import { test } from "node:test";
import { alignment, chainAt, chainsOf, decodeAreas, encodeAreas, fitAreas, freeEdge, mergeEmpties, moveChain, moveCorner, openGap, peel, piecesOf, tearPiecesOf, removeArea, scaleAreas, splitArea } from "../src/areas.js";

const minimum = (area) => (area.group === null ? 40 : 100);
const tiles = (areas, width, height) => {
  assert.equal(areas.reduce((sum, a) => sum + a.w * a.h, 0), width * height);
  for (const a of areas) for (const b of areas) if (a !== b) assert.ok(a.x + a.w <= b.x || b.x + b.w <= a.x || a.y + a.h <= b.y || b.y + b.h <= a.y, `${a.id} overlaps ${b.id}`);
};
const cross = () => [
  { id: "A", x: 0, y: 0, w: 500, h: 400, group: "A" },
  { id: "D", x: 500, y: 0, w: 500, h: 400, group: "D" },
  { id: "B", x: 0, y: 400, w: 500, h: 400, group: "B" },
  { id: "C", x: 500, y: 400, w: 500, h: 400, group: "C" },
];
const byId = (areas, id) => areas.find((area) => area.id === id);
const box = ({ x, y, w, h }) => [x, y, w, h];
let next = 0;
const newId = () => `n${++next}`;

test("the halves of a line at a cross move apart", () => {
  const { areas } = moveChain(cross(), "x", 500, 100, 60, minimum);
  assert.equal(byId(areas, "A").w, 560);
  assert.equal(byId(areas, "B").w, 500);
  tiles(areas, 1000, 800);
});

test("a rigid area holds its line", () => {
  assert.equal(moveChain(cross(), "x", 500, 100, 60, minimum, { rigid: (area) => area.id === "D" }).applied, 0);
});

test("an edge is free only when its area is alone on that side", () => {
  const areas = moveChain(cross(), "y", 400, 100, 40, minimum).areas;
  assert.deepEqual(freeEdge(areas, "A", "y", true), { pos: 440, at: 250 });
  assert.equal(freeEdge([{ id: "w", x: 0, y: 0, w: 100, h: 100, group: null }], "w", "x", true), null);
});

test("a line through a cross moves whole when asked", () => {
  const { areas } = moveChain(cross(), "x", 500, 100, 60, minimum, { through: true });
  assert.equal(byId(areas, "A").w, 560);
  assert.equal(byId(areas, "C").x, 560);
  tiles(areas, 1000, 800);
});

test("moving stops at the minimum", () => {
  const { areas, applied } = moveChain(cross(), "x", 500, 100, 900, minimum);
  assert.equal(applied, 400);
  assert.equal(byId(areas, "D").w, 100);
});

test("three peels make a pinwheel with an empty centre", () => {
  let areas = peel(cross(), "x", 500, 100, 100, minimum, newId).areas;
  areas = peel(areas, "x", 500, 600, -100, minimum, newId).areas;
  tiles(areas, 1000, 800);
  areas = peel(areas, "y", 400, 800, 100, minimum, newId).areas;
  tiles(areas, 1000, 800);
  assert.deepEqual(box(byId(areas, "A")), [0, 0, 600, 400]);
  assert.deepEqual(box(byId(areas, "D")), [600, 0, 400, 500]);
  assert.deepEqual(box(byId(areas, "C")), [400, 500, 600, 300]);
  assert.deepEqual(box(byId(areas, "B")), [0, 400, 400, 400]);
  const centre = areas.find((area) => area.group === null);
  assert.deepEqual(box(centre), [400, 400, 200, 100]);
  assert.equal(removeArea(areas, centre.id), null);
});

test("a peel keeps tiling in the other direction", () => {
  const { areas, applied } = peel(cross(), "y", 400, 200, -80, minimum, newId);
  assert.equal(applied, -80);
  tiles(areas, 1000, 800);
});

test("pieces that are nearly in line align", () => {
  const areas = peel(cross(), "x", 500, 100, 30, minimum, newId).areas;
  const chain = chainAt(areas, "x", 530, 100);
  assert.equal(alignment(areas, chain, 40), -30);
  assert.equal(alignment(areas, chain, 10), 0);
});

test("an area goes to the neighbours covering its side", () => {
  const areas = removeArea(cross(), "D");
  assert.equal(byId(areas, "A").w, 1000);
  tiles(areas, 1000, 800);
});

test("a split and a gap keep tiling", () => {
  let areas = splitArea([{ id: "w", x: 0, y: 0, w: 1000, h: 800, group: null }], "w", "left", 300, { id: "t", group: "t" });
  assert.deepEqual(box(byId(areas, "t")), [0, 0, 300, 800]);
  assert.deepEqual(box(byId(areas, "w")), [300, 0, 700, 800]);
  areas = openGap(cross(), "x", 500, 100, 200, minimum, newId);
  tiles(areas, 1000, 800);
  assert.equal(byId(areas, "A").w, 400);
  assert.equal(chainsOf(areas).filter((chain) => chain.axis === "x").length, 3);
});

test("scaling keeps areas meeting", () => {
  const areas = scaleAreas(peel(cross(), "x", 500, 100, 33, minimum, newId).areas, { width: 1000, height: 800 }, { width: 777, height: 613 });
  tiles(areas, 777, 613);
});

test("the text survives a round trip", () => {
  const text = encodeAreas(cross().map((area, index) => ({ ...area, group: index === 3 ? null : area.group })), 1000, 800, (area) => `${area.id}-1`);
  const decoded = decodeAreas(text);
  assert.equal(decoded.width, 1000);
  assert.deepEqual(box(decoded.areas[1]), [500, 0, 500, 400]);
  assert.equal(decoded.areas[0].content, "A-1");
  assert.equal(decoded.areas[3].content, "");
  assert.throws(() => decodeAreas("areas 0x0|a"));
});

const column = () => [
  { id: "t", x: 0, y: 0, w: 400, h: 800, group: "t" },
  { id: "e", x: 400, y: 0, w: 400, h: 800, group: null },
  { id: "i", x: 800, y: 0, w: 400, h: 400, group: "i" },
  { id: "d", x: 800, y: 400, w: 400, h: 400, group: "d" },
];

test("a piece of a line tears off in both directions, again and again", () => {
  let result = peel(column(), "x", 800, 100, 100, minimum, newId);
  assert.deepEqual(box(byId(result.areas, "i")), [900, 0, 300, 400]);
  assert.deepEqual(box(byId(result.areas, "d")), [800, 400, 400, 400]);
  tiles(result.areas, 1200, 800);
  result = peel(result.areas, "x", 800, 600, -150, minimum, newId);
  assert.deepEqual(box(byId(result.areas, "d")), [650, 400, 550, 400]);
  tiles(result.areas, 1200, 800);
  result = peel(result.areas, "x", 900, 100, 50, minimum, newId);
  assert.deepEqual(box(byId(result.areas, "i")), [950, 0, 250, 400]);
  tiles(result.areas, 1200, 800);
});

test("empty places that share a side become one", () => {
  const areas = mergeEmpties([
    { id: "a", x: 0, y: 0, w: 100, h: 50, group: null },
    { id: "b", x: 100, y: 0, w: 60, h: 50, group: null },
    { id: "c", x: 160, y: 0, w: 40, h: 50, group: "c" },
  ]);
  assert.equal(areas.length, 2);
  assert.equal(byId(areas, "a").w, 160);
});

test("a line is cut into pieces where borders meet it", () => {
  const chain = chainAt(column(), "x", 800, 100);
  assert.deepEqual(piecesOf(chain).map((piece) => [piece.start, piece.end]), [[0, 400], [400, 800]]);
});

test("the side being dragged takes the place first", () => {
  const areas = [
    { id: "l", x: 0, y: 0, w: 100, h: 100, group: "l" },
    { id: "e", x: 100, y: 0, w: 40, h: 100, group: null },
    { id: "r", x: 140, y: 0, w: 100, h: 100, group: "r" },
  ];
  assert.equal(byId(removeArea(areas, "e", { axis: "x", forward: true }), "r").x, 100);
  assert.equal(byId(removeArea(areas, "e", { axis: "x", forward: false }), "l").w, 140);
});

test("a window size change keeps folded strips, minimums and comes back exactly", () => {
  const rigid = (area, axis) => area.id === "t" && axis === "x";
  const areas = [
    { id: "t", x: 0, y: 0, w: 38, h: 800, group: "t" },
    { id: "m", x: 38, y: 0, w: 762, h: 800, group: null },
    { id: "r", x: 800, y: 0, w: 400, h: 800, group: "r" },
  ];
  const small = fitAreas(areas, { width: 1200, height: 800 }, { width: 500, height: 500 }, minimum, rigid);
  tiles(small, 500, 500);
  assert.equal(byId(small, "t").w, 38);
  assert.ok(byId(small, "r").w >= 100);
  const back = fitAreas(areas, { width: 1200, height: 800 }, { width: 1200, height: 800 }, minimum, rigid);
  assert.deepEqual(back.map(box), areas.map(box));
  const pressed = fitAreas([{ id: "a", x: 0, y: 0, w: 50, h: 100, group: "a" }, { id: "b", x: 50, y: 0, w: 950, h: 100, group: "b" }], { width: 1000, height: 100 }, { width: 400, height: 100 }, minimum, () => false);
  assert.equal(byId(pressed, "a").w, 100);
  tiles(pressed, 400, 100);
});

test("a corner keeps both lines when the first moves past the second's old end", () => {
  const areas = [
    { id: "l", x: 0, y: 0, w: 400, h: 800, group: "l" },
    { id: "t", x: 400, y: 0, w: 600, h: 400, group: "t" },
    { id: "b", x: 400, y: 400, w: 600, h: 400, group: "b" },
  ];
  const next = moveCorner(areas, { pos: 400, at: 399 }, { pos: 400, side: 1 }, 100, 50, minimum, () => false);
  assert.deepEqual(box(byId(next, "l")), [0, 0, 500, 800]);
  assert.deepEqual(box(byId(next, "t")), [500, 0, 500, 450]);
  tiles(next, 1000, 800);
});

// A panel along the whole left; on the right an empty place above a panel.
const besideEmpty = () => [
  { id: "L", x: 0, y: 0, w: 300, h: 800, group: "L" },
  { id: "E", x: 300, y: 0, w: 700, h: 500, group: null },
  { id: "R", x: 300, y: 500, w: 700, h: 300, group: "R" },
];

test("an empty place does not cut the piece that tears off", () => {
  const [chain] = chainsOf(besideEmpty()).filter((line) => line.axis === "x");
  const pieces = tearPiecesOf(chain).map(({ start, end }) => [start, end]);
  assert.deepEqual(pieces, [[0, 800], [500, 800]], "beside the empty place the whole edge, between two panels their joint");
});

test("a panel tears into an empty place, not only away from it", () => {
  const { areas, applied } = peel(besideEmpty(), "x", 300, 200, 50, minimum, newId);
  assert.equal(applied, 50);
  assert.equal(byId(areas, "L").w, 350);
  tiles(areas, 1000, 800);
});
