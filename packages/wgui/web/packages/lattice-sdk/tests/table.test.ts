import assert from "node:assert/strict";
import { test } from "node:test";
import { BinaryColumn, decodeTableColumns, decodeTableWindow, readTableCell } from "../src/index.ts";

// The buffer of Table::readBinaryWindow with columns I64, Utf8, Bool, Rgba8, F64: 24-byte 2D header, every section padded to 8 bytes.
function sampleWindow(): DataView {
  // Header 24 + 5 types -> padded 32
  // I64 (2*8=16) @ 32..48
  // Utf8: offsets (3*4=12) + "okа" (4 bytes) = 16 @ 48..64
  // Bool (2 -> padded 8) @ 64..72
  // Rgba8 (2*4=8) @ 72..80
  // F64 (2*8=16) @ 80..96
  const bytes = new Uint8Array(96);
  const view = new DataView(bytes.buffer);
  [7, 3, 2, 5, 0, 5].forEach((value, i) => view.setUint32(i * 4, value, true));
  bytes.set([BinaryColumn.I64, BinaryColumn.Utf8, BinaryColumn.Bool, BinaryColumn.Rgba8, BinaryColumn.F64], 24);
  view.setBigInt64(32, 10n, true);
  view.setBigInt64(40, -2n, true);
  [0, 2, 4].forEach((value, i) => view.setUint32(48 + i * 4, value, true));
  bytes.set(new TextEncoder().encode("okа"), 60);
  bytes.set([1, 0], 64);
  bytes.set([0x12, 0x34, 0x56, 0xff, 0xaa, 0xbb, 0xcc, 0x80], 72);
  view.setFloat64(80, 3.5, true);
  view.setFloat64(88, -0.25, true);
  return view;
}

test("decodeTableColumns and decodeTableWindow read typed columns including unified Rgba8", () => {
  const view = sampleWindow();
  const cols = decodeTableColumns(view);
  assert.equal(cols.total, 7);
  assert.equal(cols.first, 3);
  assert.equal(cols.count, 2);
  assert.equal(cols.totalCols, 5);
  assert.equal(cols.firstCol, 0);
  assert.equal(readTableCell(cols.columns[0], cols.types[0], 0), 10);
  assert.equal(readTableCell(cols.columns[1], cols.types[1], 1), "а");
  assert.equal(readTableCell(cols.columns[3], cols.types[3], 0), "#123456");
  assert.equal(readTableCell(cols.columns[3], cols.types[3], 1), "#aabbcc80");
  assert.equal(readTableCell(cols.columns[4], cols.types[4], 0), 3.5);

  const decoded = decodeTableWindow(view);
  assert.equal(decoded.total, 7);
  assert.equal(decoded.first, 3);
  assert.deepEqual(decoded.rows, [
    [10, "ok", true, "#123456", 3.5],
    [-2, "а", false, "#aabbcc80", -0.25],
  ]);
});

test("decodeTableColumns handles empty 0-row binary window without reading Utf8 offsets", () => {
  const bytes = new Uint8Array(32);
  const view = new DataView(bytes.buffer);
  [0, 0, 0, 5, 0, 5].forEach((value, i) => view.setUint32(i * 4, value, true));
  bytes.set([BinaryColumn.I64, BinaryColumn.Utf8, BinaryColumn.Bool, BinaryColumn.Rgba8, BinaryColumn.F64], 24);
  const decoded = decodeTableWindow(view);
  assert.deepEqual(decoded, { total: 0, first: 0, rows: [] });
});

test("decodeTableColumns handles unaligned DataView slices", () => {
  const raw = new Uint8Array(sampleWindow().buffer);
  const padded = new Uint8Array(raw.byteLength + 1);
  padded.set(raw, 1);
  const unaligned = new DataView(padded.buffer, 1, raw.byteLength);
  const decoded = decodeTableWindow(unaligned);
  assert.deepEqual(decoded.rows[0], [10, "ok", true, "#123456", 3.5]);
});

test("decodeTableColumns rejects unknown column types and truncated or malformed buffers", () => {
  assert.throws(() => decodeTableColumns(new DataView(new ArrayBuffer(8))), /Truncated table header/);

  const badType = sampleWindow();
  badType.setUint8(24, 42);
  assert.throws(() => decodeTableWindow(badType), /Unknown table column type 42/);

  const truncated = new DataView(sampleWindow().buffer, 0, 84);
  assert.throws(() => decodeTableColumns(truncated), /Truncated table F64 column/);

  const badUtf8 = sampleWindow();
  badUtf8.setUint32(52, 99, true); // offsets[1] > offsets[2]
  assert.throws(() => decodeTableColumns(badUtf8), /Invalid Utf8 column offsets/);
});
