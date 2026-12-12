import type { Ref } from "vue";
import { BinaryColumn, readTableCell, type BinaryTableColumns, type LatticeValue } from "../../../packages/lattice-sdk/src/index.ts";
import { formatValue } from "../../controls/format.js";
import type { TableColumn, TableFonts } from "./types.ts";

const MaxWidth = 320;
const MinWidth = 32;
const FieldChrome = 20;
const Swatch = 28 + 6;
const VectorGap = 4;
const Checkbox = 20;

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
    const ctx = ensureContext(probe.value ?? probeLabel.value);
    if (!ctx) return text.length * 8;
    if (ctx.font !== font) ctx.font = font;
    return Math.ceil(ctx.measureText(text).width);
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
      return Math.min(MaxWidth, Math.max(header, baselineWidth(types[c], kinds[c], fonts), MinWidth));
    });
  }

  function computeGrownWidths(columns: TableColumn[], current: number[], types: Array<string | null>, kinds: number[], rows: LatticeValue[][]): number[] | null {
    const fonts = readFonts();
    if (!fonts) return null;
    const next = initialWidths(columns, current, types, kinds, fonts);
    if (context && context.font !== fonts.fieldFont) context.font = fonts.fieldFont;
    for (const row of rows) {
      for (let c = 0; c < row.length; ++c) {
        const w = cellWidth(row[c], types[c], fonts, next[c] ?? MinWidth);
        if (w > (next[c] ?? 0)) next[c] = Math.min(MaxWidth, w);
      }
    }
    return next.some((width, c) => width !== current[c]) ? next : null;
  }

  function computeGrownBinaryWidths(columns: TableColumn[], current: number[], types: Array<string | null>, kinds: number[], decoded: BinaryTableColumns): number[] | null {
    const fonts = readFonts();
    if (!fonts) return null;
    const next = initialWidths(columns, current, types, kinds, fonts);
    if (context && context.font !== fonts.fieldFont) context.font = fonts.fieldFont;
    for (let i = 0; i < decoded.count; ++i) {
      for (let c = 0; c < decoded.types.length; ++c) {
        const value = readTableCell(decoded.columns[c], decoded.types[c], i);
        const w = cellWidth(value, types[c], fonts, next[c] ?? MinWidth);
        if (w > (next[c] ?? 0)) next[c] = Math.min(MaxWidth, w);
      }
    }
    return next.some((width, c) => width !== current[c]) ? next : null;
  }

  return {
    ensureContext,
    readFonts,
    measureText,
    computeGrownWidths,
    computeGrownBinaryWidths,
    invalidate: (): void => { cachedFonts = null; },
  };
}
