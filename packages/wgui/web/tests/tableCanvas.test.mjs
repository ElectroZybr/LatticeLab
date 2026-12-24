import assert from "node:assert/strict";
import { test } from "node:test";
import { ref } from "vue";
import { BinaryColumn } from "../packages/lattice-sdk/src/index.ts";
import { computeCanvasWindow, computeColumnLayout, hitTestCell, quantizeUp } from "../src/panel/tableView/geometry.ts";
import { createTextMeasurer, formatCellTooltip, MaxColumnWidth } from "../src/panel/tableView/measure.ts";
import { uiTypeForBinary } from "../src/panel/tableView/types.ts";

test("quantizeUp snaps positive values to multiples of step", () => {
  assert.equal(quantizeUp(0, 256), 256);
  assert.equal(quantizeUp(1, 256), 256);
  assert.equal(quantizeUp(256, 256), 256);
  assert.equal(quantizeUp(257, 256), 512);
});

test("computeColumnLayout and hitTestCell match CSS grid track geometry", () => {
  const layout = computeColumnLayout(34, 24, [110, 80, 60], 3, 16);
  assert.equal(layout.indexLeft, 34);
  assert.deepEqual([...layout.colLefts], [61, 174, 257]);
  assert.deepEqual([...layout.colRights], [171, 254, 317]);
  assert.equal(layout.totalWidth, 336);

  assert.equal(hitTestCell(-1, 10, layout, 30, 10), null);
  assert.equal(hitTestCell(10, 300, layout, 30, 10), null);
  assert.deepEqual(hitTestCell(40, 15, layout, 30, 10), { row: 0, col: -1 });
  assert.deepEqual(hitTestCell(61, 45, layout, 30, 10), { row: 1, col: 0 });
  assert.deepEqual(hitTestCell(172, 45, layout, 30, 10), { row: 1, col: -1 });
  assert.deepEqual(hitTestCell(174, 65, layout, 30, 10), { row: 2, col: 1 });
  assert.deepEqual(hitTestCell(316, 299, layout, 30, 10), { row: 9, col: 2 });
  assert.equal(hitTestCell(336, 15, layout, 30, 10), null);
});

test("computeCanvasWindow handles empty tables cleanly", () => {
  assert.deepEqual(computeCanvasWindow(0, 30, 600, 100, 186), {
    wrapHeight: 0,
    canvasOffsetY: 0,
    firstRow: 0,
    lastRow: -1,
  });
});

test("computeCanvasWindow snaps offset to rowHeight and aligns scrolled middle rows", () => {
  const win = computeCanvasWindow(1000, 30, 600, 2300, 186, 2, 256);
  assert.equal(win.wrapHeight, 768);
  assert.equal(win.canvasOffsetY % 30, 0);
  const viewTop = 2300 - 186;
  assert.ok(win.canvasOffsetY <= viewTop - 60);
  assert.ok(win.canvasOffsetY + win.wrapHeight >= viewTop + 600 + 60);
  assert.equal(win.canvasOffsetY + (71 * 30 - win.canvasOffsetY), 71 * 30);
  assert.ok(win.firstRow <= 71 && 71 <= win.lastRow);
});

test("computeCanvasWindow clamps at bottom of large table without clipping last row", () => {
  const totalRows = 1000;
  const rowHeight = 30;
  const totalH = totalRows * rowHeight;
  const win = computeCanvasWindow(totalRows, rowHeight, 600, totalH, 186, 2, 256);
  assert.equal(win.canvasOffsetY, totalH - win.wrapHeight);
  assert.equal(win.lastRow, totalRows - 1);
  const lastRowYInWrap = (totalRows - 1) * rowHeight - win.canvasOffsetY;
  assert.ok(lastRowYInWrap >= 0 && lastRowYInWrap + rowHeight <= win.wrapHeight);
});

test("computeCanvasWindow fits small tables inside exact total height", () => {
  const win = computeCanvasWindow(5, 30, 600, 0, 186, 2, 256);
  assert.deepEqual(win, {
    wrapHeight: 150,
    canvasOffsetY: 0,
    firstRow: 0,
    lastRow: 4,
  });
});

test("uiTypeForBinary maps BinaryColumn kinds to UI editor types", () => {
  assert.equal(uiTypeForBinary(BinaryColumn.F64), "float");
  assert.equal(uiTypeForBinary(BinaryColumn.I64), "int");
  assert.equal(uiTypeForBinary(BinaryColumn.Bool), "bool");
  assert.equal(uiTypeForBinary(BinaryColumn.Rgba8), "string");
  assert.equal(uiTypeForBinary(BinaryColumn.Utf8), "string");
  assert.equal(uiTypeForBinary(BinaryColumn.Null), null);
});

function makeUtf8Binary(strings) {
  const enc = new TextEncoder();
  const encoded = strings.map((s) => enc.encode(s));
  const offsets = new Uint32Array(strings.length + 1);
  let total = 0;
  for (let i = 0; i < encoded.length; ++i) {
    offsets[i] = total;
    total += encoded[i].byteLength;
  }
  offsets[strings.length] = total;
  const pool = new Uint8Array(total);
  for (let i = 0; i < encoded.length; ++i) pool.set(encoded[i], offsets[i]);
  return { offsets, buffer: pool.buffer, bytesStart: 0, poolBytes: total };
}

test("computeGrownBinaryWidths grows columns across subsequent frames up to MaxColumnWidth", () => {
  const ctx = { font: "", measureText: (text) => ({ width: text.length * 8 }) };
  const doc = {
    createElement: () => ({ getContext: () => ctx }),
    defaultView: { getComputedStyle: () => ({ fontWeight: "400", fontSize: "12px", fontFamily: "mono" }) },
  };
  const fakeEl = { ownerDocument: doc };
  const measurer = createTextMeasurer(ref(fakeEl), ref(fakeEl));
  const cols = [
    { name: "kind", type: "string", readable: true },
    { name: "device", type: "string", readable: true },
    { name: "path", type: "string", readable: true },
  ];
  const types = ["string", "string", "string"];
  const kinds = [BinaryColumn.Utf8, BinaryColumn.Utf8, BinaryColumn.Utf8];

  const frame1 = {
    total: 1, first: 0, count: 1, totalCols: 3, firstCol: 0,
    types: new Uint8Array(kinds),
    columns: [makeUtf8Binary(["run"]), makeUtf8Binary(["gpu0"]), makeUtf8Binary(["predict"])],
  };
  const w1 = measurer.computeGrownBinaryWidths(cols, [], types, kinds, frame1);
  assert.ok(w1 && w1[0] === 52 && w1[1] === 68 && w1[2] === 76);

  const longPath = "interactions/very/long/submodule/name/exceeding/max/column/width";
  const frame2 = {
    total: 2, first: 0, count: 2, totalCols: 3, firstCol: 0,
    types: new Uint8Array(kinds),
    columns: [
      makeUtf8Binary(["run", "copy"]),
      makeUtf8Binary(["gpu0", "cpu0 -> gpu0"]),
      makeUtf8Binary(["predict", longPath]),
    ],
  };
  const w2 = measurer.computeGrownBinaryWidths(cols, w1, types, kinds, frame2);
  assert.ok(w2 && w2[1] === 116 && w2[2] === MaxColumnWidth);
  assert.equal(measurer.computeGrownBinaryWidths(cols, w2, types, kinds, frame2), null);
});

test("formatCellTooltip returns full value when truncated and column type when it fits", () => {
  const measure = (s) => s.length * 8;
  assert.equal(formatCellTooltip("gpu0", "string", 80, measure), "string");
  const full = "interactions/very/long/name/that/clips/with/ellipsis";
  assert.equal(formatCellTooltip(full, "string", 120, measure), full);
  assert.equal(formatCellTooltip("", "string", 120, measure), "string");
});
