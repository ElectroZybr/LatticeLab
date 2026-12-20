import type { LatticeValue } from "./types.ts";

// BinaryColumnType of lattice-tools/TableAPI.hpp.
export const BinaryColumn = {
  Null: 0,
  F32: 1,
  F64: 2,
  I32: 3,
  U32: 4,
  I64: 5,
  Bool: 6,
  Rgba8: 7,
  Utf8: 8,
} as const;

export interface Utf8Column {
  offsets: Uint32Array;
  buffer: ArrayBufferLike;
  bytesStart: number;
  poolBytes: number;
}

export type BinaryColumnData =
  | null
  | Float32Array
  | Float64Array
  | Int32Array
  | Uint32Array
  | BigInt64Array
  | Uint8Array
  | Utf8Column;

/** Zero-copy columnar view of `Table::readBinaryWindow` (layout in lattice-tools/TableAPI.hpp). */
export interface BinaryTableColumns {
  total: number;
  first: number;
  count: number;
  totalCols: number;
  firstCol: number;
  types: Uint8Array;
  columns: BinaryColumnData[];
}

/** Materialized rows of a `Lattice::Table` window in table order. */
export interface BinaryTableWindow {
  total: number;
  first: number;
  rows: LatticeValue[][];
}

const HeaderSize = 24;
const utf8 = new TextDecoder();
const align8 = (pos: number): number => (pos + 7) & ~7;

function requireBounds(cursor: number, span: number, endOffset: number, label: string): void {
  if (span < 0 || cursor + span > endOffset) throw new Error(`Truncated table ${label}`);
}

export function formatRgba8(bytes: Uint8Array, row: number): string {
  const off = row * 4;
  const hex = (n: number): string => (bytes[off + n] ?? 0).toString(16).padStart(2, "0");
  const alpha = bytes[off + 3] ?? 255;
  return alpha === 255 ? `#${hex(0)}${hex(1)}${hex(2)}` : `#${hex(0)}${hex(1)}${hex(2)}${hex(3)}`;
}

export function readTableCell(data: BinaryColumnData | undefined, type: number | undefined, row: number): LatticeValue {
  if (!data || type === undefined || row < 0) return null;
  switch (type) {
    case BinaryColumn.F32:
    case BinaryColumn.F64:
    case BinaryColumn.I32:
    case BinaryColumn.U32:
      return (data as Float32Array | Float64Array | Int32Array | Uint32Array)[row] ?? null;
    case BinaryColumn.I64: {
      const value = (data as BigInt64Array)[row];
      return value === undefined ? null : Number(value);
    }
    case BinaryColumn.Bool: {
      const value = (data as Uint8Array)[row];
      return value === undefined ? null : value !== 0;
    }
    case BinaryColumn.Rgba8:
      return row * 4 + 3 < (data as Uint8Array).byteLength ? formatRgba8(data as Uint8Array, row) : null;
    case BinaryColumn.Utf8: {
      const col = data as Utf8Column;
      const start = col.offsets[row];
      const end = col.offsets[row + 1];
      if (start === undefined || end === undefined || end < start || end > col.poolBytes) return null;
      return utf8.decode(new Uint8Array(col.buffer, col.bytesStart + start, end - start));
    }
    default:
      return null;
  }
}

/** Zero-copy column decoder with strict bounds checking; throws on truncated buffers or unknown column types. */
export function decodeTableColumns(view: DataView): BinaryTableColumns {
  if (view.byteLength < HeaderSize) throw new Error("Truncated table header");
  const endOffset = view.byteOffset + view.byteLength;
  const total = view.getUint32(0, true);
  const first = view.getUint32(4, true);
  const count = view.getUint32(8, true);
  const totalCols = view.getUint32(12, true);
  const firstCol = view.getUint32(16, true);
  const colCount = view.getUint32(20, true);
  if (view.byteLength < HeaderSize + colCount) throw new Error("Truncated table column types");

  const types = new Uint8Array(view.buffer, view.byteOffset + HeaderSize, colCount);
  let cursor = view.byteOffset + align8(HeaderSize + colCount);
  if (cursor > endOffset) throw new Error("Truncated table header padding");

  const aligned4 = (view.byteOffset & 3) === 0;
  const aligned8 = (view.byteOffset & 7) === 0;
  const columns = new Array<BinaryColumnData>(colCount);

  for (let c = 0; c < colCount; ++c) {
    const kind = types[c]!;
    switch (kind) {
      case BinaryColumn.Null:
        columns[c] = null;
        break;
      case BinaryColumn.F32: {
        const span = align8(count * 4);
        requireBounds(cursor, span, endOffset, "F32 column");
        columns[c] = aligned4 ? new Float32Array(view.buffer, cursor, count) : new Float32Array(view.buffer.slice(cursor, cursor + count * 4));
        cursor += span;
        break;
      }
      case BinaryColumn.F64: {
        const span = count * 8;
        requireBounds(cursor, span, endOffset, "F64 column");
        columns[c] = aligned8 ? new Float64Array(view.buffer, cursor, count) : new Float64Array(view.buffer.slice(cursor, cursor + span));
        cursor += span;
        break;
      }
      case BinaryColumn.I32: {
        const span = align8(count * 4);
        requireBounds(cursor, span, endOffset, "I32 column");
        columns[c] = aligned4 ? new Int32Array(view.buffer, cursor, count) : new Int32Array(view.buffer.slice(cursor, cursor + count * 4));
        cursor += span;
        break;
      }
      case BinaryColumn.U32: {
        const span = align8(count * 4);
        requireBounds(cursor, span, endOffset, "U32 column");
        columns[c] = aligned4 ? new Uint32Array(view.buffer, cursor, count) : new Uint32Array(view.buffer.slice(cursor, cursor + count * 4));
        cursor += span;
        break;
      }
      case BinaryColumn.I64: {
        const span = count * 8;
        requireBounds(cursor, span, endOffset, "I64 column");
        columns[c] = aligned8 ? new BigInt64Array(view.buffer, cursor, count) : new BigInt64Array(view.buffer.slice(cursor, cursor + span));
        cursor += span;
        break;
      }
      case BinaryColumn.Bool: {
        const span = align8(count);
        requireBounds(cursor, span, endOffset, "Bool column");
        columns[c] = new Uint8Array(view.buffer, cursor, count);
        cursor += span;
        break;
      }
      case BinaryColumn.Rgba8: {
        const span = align8(count * 4);
        requireBounds(cursor, span, endOffset, "Rgba8 column");
        columns[c] = new Uint8Array(view.buffer, cursor, count * 4);
        cursor += span;
        break;
      }
      case BinaryColumn.Utf8: {
        if (count === 0) {
          columns[c] = { offsets: new Uint32Array(0), buffer: view.buffer, bytesStart: cursor, poolBytes: 0 };
          break;
        }
        const offsetsBytes = (count + 1) * 4;
        requireBounds(cursor, offsetsBytes, endOffset, "Utf8 offsets");
        const offsets = aligned4
          ? new Uint32Array(view.buffer, cursor, count + 1)
          : new Uint32Array(view.buffer.slice(cursor, cursor + offsetsBytes));
        const poolBytes = offsets[count] ?? 0;
        const span = align8(offsetsBytes + poolBytes);
        requireBounds(cursor, span, endOffset, "Utf8 pool");
        for (let r = 0; r < count; ++r) {
          if (offsets[r]! > offsets[r + 1]! || offsets[r + 1]! > poolBytes) {
            throw new Error("Invalid Utf8 column offsets");
          }
        }
        columns[c] = { offsets, buffer: view.buffer, bytesStart: cursor + offsetsBytes, poolBytes };
        cursor += span;
        break;
      }
      default:
        throw new Error(`Unknown table column type ${kind}`);
    }
  }
  return { total, first, count, totalCols, firstCol, types, columns };
}

/** Rows of the window in table order; unknown column types and truncated buffers throw. */
export function decodeTableWindow(view: DataView): BinaryTableWindow {
  const decoded = decodeTableColumns(view);
  const colCount = decoded.types.length;
  const rows = Array.from({ length: decoded.count }, (_, r) => {
    const row = new Array<LatticeValue>(colCount);
    for (let c = 0; c < colCount; ++c) row[c] = readTableCell(decoded.columns[c], decoded.types[c], r);
    return row;
  });
  return { total: decoded.total, first: decoded.first, rows };
}
