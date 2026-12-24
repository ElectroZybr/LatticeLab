import type { Ref } from "vue";
import {
  BinaryColumn, readTableCell,
  type BinaryColumnData, type BinaryTableColumns, type LatticeValue, type Utf8Column,
} from "../../../packages/lattice-sdk/src/index.ts";
import { formatValue } from "../../controls/format.js";
import type { TableColumn, TableFonts, TableTheme } from "./types.ts";

export const MaxColumnWidth = 320;
const MinWidth = 32;
const FieldChrome = 20;
const Swatch = 28 + 6;
const VectorGap = 4;
const Checkbox = 20;
const MaxWidthCache = 1024;

export function formatCellTooltip(
  text: string,
  fallback: string | undefined,
  availWidth: number,
  measureWidth: (value: string) => number,
): string {
  if (text && availWidth > 0 && measureWidth(text) > availWidth) return text;
  return fallback ?? "";
}

export function findScroller(element: HTMLElement | null): HTMLElement | null {
  for (let parent = element?.parentElement ?? null; parent; parent = parent.parentElement) {
    const view = parent.ownerDocument.defaultView;
    if (!view) continue;
    const { overflowY } = view.getComputedStyle(parent);
    if (overflowY === "auto" || overflowY === "scroll") return parent;
  }
  return null;
}

export function createTextMeasurer(probe: Ref<HTMLElement | null>, probeLabel: Ref<HTMLElement | null>) {
  let context: CanvasRenderingContext2D | null = null;
  let cachedFonts: TableFonts | null = null;
  const widthCache = new Map<string, number>();

  function ensureContext(element: HTMLElement | null): CanvasRenderingContext2D | null {
    if (!context && element) context = element.ownerDocument.createElement("canvas").getContext("2d");
    return context;
  }

  function readFonts(): TableFonts | null {
    if (cachedFonts) return cachedFonts;
    if (!probe.value || !probeLabel.value) return null;
    const ctx = ensureContext(probe.value);
    const view = probe.value.ownerDocument.defaultView;
    if (!ctx || !view) return null;
    const fieldStyle = view.getComputedStyle(probe.value);
    const labelStyle = view.getComputedStyle(probeLabel.value);
    const fieldFont = `${fieldStyle.fontWeight} ${fieldStyle.fontSize} ${fieldStyle.fontFamily}`;
    const labelFont = `${labelStyle.fontWeight} ${labelStyle.fontSize} ${labelStyle.fontFamily}`;
    ctx.font = fieldFont;
    const maxCharWidth = Math.max(ctx.measureText("0").width, ctx.measureText("W").width);
    cachedFonts = { fieldFont, labelFont, maxCharWidth };
    return cachedFonts;
  }

  function measureText(text: string, font: string): number {
    const key = `${font}\0${text}`;
    const cached = widthCache.get(key);
    if (cached !== undefined) return cached;
    const ctx = ensureContext(probe.value ?? probeLabel.value);
    if (!ctx) return text.length * 8;
    if (ctx.font !== font) ctx.font = font;
    const width = Math.ceil(ctx.measureText(text).width);
    if (widthCache.size >= MaxWidthCache) widthCache.clear();
    widthCache.set(key, width);
    return width;
  }

  function cellWidth(value: LatticeValue | undefined, type: string | null | undefined, fonts: TableFonts, minWidth: number): number {
    if (value == null) return 0;
    if (type === "bool") return Checkbox;
    if (Array.isArray(value)) {
      const items = value.map((item) => formatValue(item, "float"));
      const upper = items.reduce((sum, item) => sum + item.length * fonts.maxCharWidth + FieldChrome, 0) + VectorGap * (items.length - 1);
      if (upper <= minWidth) return 0;
      return items.reduce((sum, item) => sum + measureText(item, fonts.fieldFont) + FieldChrome, 0) + VectorGap * (items.length - 1);
    }
    const text = formatValue(value, type);
    const swatch = /^#[0-9a-f]{6}/i.test(text) ? Swatch : 0;
    if (text.length * fonts.maxCharWidth + FieldChrome + swatch <= minWidth) return 0;
    return measureText(text, fonts.fieldFont) + FieldChrome + swatch;
  }

  function baselineWidth(type: string | null | undefined, kind: number | undefined, fonts: TableFonts): number {
    if (type === "bool") return Checkbox + FieldChrome;
    if (kind === BinaryColumn.Rgba8) return measureText("#00000000", fonts.fieldFont) + FieldChrome + Swatch;
    if (type === "float") return measureText("-0.0000000000", fonts.fieldFont) + FieldChrome;
    if (type === "int") return measureText("-000000", fonts.fieldFont) + FieldChrome;
    return 0;
  }

  function initialWidths(columns: TableColumn[], current: number[], types: Array<string | null>, kinds: number[], fonts: TableFonts): number[] {
    return columns.map((column, c) => {
      if (current[c] !== undefined) return current[c]!;
      const header = measureText(column.name, fonts.labelFont) + FieldChrome;
      return Math.min(MaxColumnWidth, Math.max(header, baselineWidth(types[c], kinds[c], fonts), MinWidth));
    });
  }

  function growUtf8Column(utf8: Utf8Column, count: number, type: string | null | undefined, fonts: TableFonts, startWidth: number): number {
    let width = startWidth;
    const pool = new Uint8Array(utf8.buffer, utf8.bytesStart, utf8.poolBytes);
    for (let i = 0; i < count && width < MaxColumnWidth; ++i) {
      const start = utf8.offsets[i] ?? 0;
      const byteLen = (utf8.offsets[i + 1] ?? start) - start;
      const swatch = byteLen >= 7 && pool[start] === 0x23 ? Swatch : 0;
      if (byteLen * fonts.maxCharWidth + FieldChrome + swatch <= width) continue;
      const w = cellWidth(readTableCell(utf8, BinaryColumn.Utf8, i), type, fonts, width);
      if (w > width) width = Math.min(MaxColumnWidth, w);
    }
    return width;
  }

  function growBinaryColumn(colData: BinaryColumnData | undefined, colKind: number | undefined, count: number, type: string | null | undefined, fonts: TableFonts, startWidth: number): number {
    if (!colData || startWidth >= MaxColumnWidth || colKind === BinaryColumn.Null || colKind === BinaryColumn.Bool || colKind === BinaryColumn.Rgba8) {
      return startWidth;
    }
    if (colKind === BinaryColumn.Utf8) return growUtf8Column(colData as Utf8Column, count, type, fonts, startWidth);
    let width = startWidth;
    for (let i = 0; i < count && width < MaxColumnWidth; ++i) {
      const w = cellWidth(readTableCell(colData, colKind, i), type, fonts, width);
      if (w > width) width = Math.min(MaxColumnWidth, w);
    }
    return width;
  }

  function computeGrownWidths(columns: TableColumn[], current: number[], types: Array<string | null>, kinds: number[], rows: LatticeValue[][]): number[] | null {
    const fonts = readFonts();
    if (!fonts) return null;
    const next = initialWidths(columns, current, types, kinds, fonts);
    for (const row of rows) {
      for (let c = 0; c < row.length; ++c) {
        if ((next[c] ?? 0) >= MaxColumnWidth) continue;
        const w = cellWidth(row[c], types[c], fonts, next[c] ?? MinWidth);
        if (w > (next[c] ?? 0)) next[c] = Math.min(MaxColumnWidth, w);
      }
    }
    return next.some((width, c) => width !== current[c]) ? next : null;
  }

  function computeGrownBinaryWidths(columns: TableColumn[], current: number[], types: Array<string | null>, kinds: number[], decoded: BinaryTableColumns): number[] | null {
    const fonts = readFonts();
    if (!fonts) return null;
    const next = initialWidths(columns, current, types, kinds, fonts);
    for (let c = 0; c < decoded.types.length; ++c) {
      next[c] = growBinaryColumn(decoded.columns[c], decoded.types[c], decoded.count, types[c], fonts, next[c] ?? MinWidth);
    }
    return next.some((width, c) => width !== current[c]) ? next : null;
  }

  function resolveCellTooltip(
    column: TableColumn | undefined,
    type: string | null | undefined,
    value: LatticeValue | undefined,
    isColor: boolean,
    cellWidthPx: number,
    theme: TableTheme | null,
  ): string {
    const fonts = readFonts();
    if (!column?.readable || !fonts || type === "bool" || value === undefined || value === null) return column?.type ?? "";
    const text = formatValue(value, type);
    const pad = (theme ? theme.textPadLeft + theme.textPadRight : 18) + (isColor ? Math.min(28, Math.max(0, cellWidthPx - 4)) + 6 : 0);
    return formatCellTooltip(text, column.type, cellWidthPx - pad, (s) => measureText(s, fonts.fieldFont));
  }

  function resolveHeaderTooltip(column: TableColumn, cellWidthPx: number): string {
    const fonts = readFonts();
    if (!fonts) return column.type ?? "";
    return formatCellTooltip(column.name, column.type, cellWidthPx - 18, (s) => measureText(s, fonts.labelFont));
  }

  return {
    ensureContext,
    readFonts,
    measureText,
    computeGrownWidths,
    computeGrownBinaryWidths,
    resolveCellTooltip,
    resolveHeaderTooltip,
    invalidate: (): void => { cachedFonts = null; widthCache.clear(); },
  };
}
