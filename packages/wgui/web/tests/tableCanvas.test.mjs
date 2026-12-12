import assert from "node:assert/strict";
import { test } from "node:test";
import { BinaryColumn } from "../packages/lattice-sdk/src/index.ts";
import { computeCanvasWindow, computeColumnLayout, hitTestCell, quantizeUp } from "../src/panel/tableView/geometry.ts";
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
