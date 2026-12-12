import assert from "node:assert/strict";
import { test } from "node:test";
import { BinaryColumn, decodeTableColumns, decodeTableWindow, readTableCell } from "../src/index.ts";

// The buffer of Table::readBinaryWindow with columns I64, Utf8, Bool, Rgba8, F64: every section padded to 8 bytes.
function sampleWindow(): DataView {
  // Header 16 + 5 types -> padded 24
  // I64 (2*8=16) @ 24..40
  // Utf8: offsets (3*4=12) + "okа" (4 bytes) = 16 @ 40..56
  // Bool (2 -> padded 8) @ 56..64
  // Rgba8 (2*4=8) @ 64..72
  // F64 (2*8=16) @ 72..88
  const bytes = new Uint8Array(88);
  const view = new DataView(bytes.buffer);
  [7, 3, 2, 5].forEach((value, i) => view.setUint32(i * 4, value, true));
  bytes.set([BinaryColumn.I64, BinaryColumn.Utf8, BinaryColumn.Bool, BinaryColumn.Rgba8, BinaryColumn.F64], 16);
  view.setBigInt64(24, 10n, true);
  view.setBigInt64(32, -2n, true);
  [0, 2, 4].forEach((value, i) => view.setUint32(40 + i * 4, value, true));
  bytes.set(new TextEncoder().encode("okа"), 52);
  bytes.set([1, 0], 56);
  bytes.set([0x12, 0x34, 0x56, 0xff, 0xaa, 0xbb, 0xcc, 0x80], 64);
  view.setFloat64(72, 3.5, true);
  view.setFloat64(80, -0.25, true);
  return view;
}

test("decodeTableColumns and decodeTableWindow read typed columns including unified Rgba8", () => {
  const view = sampleWindow();
  const cols = decodeTableColumns(view);
  assert.equal(cols.total, 7);
  assert.equal(cols.first, 3);
  assert.equal(cols.count, 2);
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
  badType.setUint8(16, 42);
  assert.throws(() => decodeTableWindow(badType), /Unknown table column type 42/);

  const truncated = new DataView(sampleWindow().buffer, 0, 76);
  assert.throws(() => decodeTableColumns(truncated), /Truncated table F64 column/);

  const badUtf8 = sampleWindow();
  badUtf8.setUint32(44, 99, true); // offsets[1] > offsets[2]
  assert.throws(() => decodeTableColumns(badUtf8), /Invalid Utf8 column offsets/);
});
