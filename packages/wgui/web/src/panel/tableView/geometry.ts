import type { CanvasWindow, ColumnLayout, HitCell, TableTheme } from "./types.ts";

export const CanvasQuant = 256;
export const MaxFullCanvasWidth = 4096;

function parsePx(value: string, fallback = 0): number {
  const parsed = Number.parseFloat(value);
  return Number.isFinite(parsed) ? parsed : fallback;
}

export function quantizeUp(value: number, step = CanvasQuant): number {
  return Math.max(step, Math.ceil(Math.max(1, value) / step) * step);
}

export function computeCanvasWindow(
  totalRows: number,
  rowHeight: number,
  scrollerHeight: number,
  scrollTop: number,
  bodyOffsetTop: number,
  overscanRows = 2,
  quantStep = CanvasQuant,
): CanvasWindow {
  if (totalRows <= 0 || rowHeight <= 0) {
    return { wrapHeight: 0, canvasOffsetY: 0, firstRow: 0, lastRow: -1 };
  }
  const totalH = totalRows * rowHeight;
  const safeScrollerH = Math.max(rowHeight, scrollerHeight || 0);
  const overscanPx = Math.max(0, overscanRows) * rowHeight;
  const desiredWrapH = safeScrollerH + 2 * overscanPx + rowHeight;
  const wrapHeight = Math.min(totalH, quantizeUp(Math.max(desiredWrapH, quantStep), quantStep));
  const maxOffsetY = Math.max(0, totalH - wrapHeight);
  const viewTopInBody = Math.max(0, scrollTop - Math.max(0, bodyOffsetTop));
  const rawOffsetY = Math.max(0, viewTopInBody - overscanPx);
  const snappedOffsetY = Math.floor(rawOffsetY / rowHeight) * rowHeight;
  const canvasOffsetY = Math.max(0, Math.min(maxOffsetY, snappedOffsetY));
  const firstRow = Math.max(0, Math.floor(canvasOffsetY / rowHeight));
  const lastRow = Math.min(totalRows - 1, Math.ceil((canvasOffsetY + wrapHeight) / rowHeight) - 1);
  return { wrapHeight, canvasOffsetY, firstRow, lastRow };
}

export function computeColumnLayout(
  gutterPx: number,
  indexWidth: number,
  colWidths: number[],
  columnGap: number,
  paddingInlinePx: number,
): ColumnLayout {
  const count = colWidths.length;
  const colLefts = new Float64Array(count);
  const colRights = new Float64Array(count);
  const indexLeft = gutterPx;
  let x = indexLeft + indexWidth + columnGap;
  for (let c = 0; c < count; ++c) {
    const w = colWidths[c] ?? 64;
    colLefts[c] = x;
    colRights[c] = x + w;
    x += w + columnGap;
  }
  const totalWidth = x + paddingInlinePx;
  return { indexLeft, indexWidth, gutterPx, paddingInlinePx, colLefts, colRights, totalWidth };
}

export function hitTestCell(
  offsetX: number,
  offsetY: number,
  layout: ColumnLayout | null,
  rowHeight: number,
  totalRows: number,
): HitCell | null {
  if (!layout || totalRows <= 0 || rowHeight <= 0 || offsetY < 0 || offsetX < 0) return null;
  const row = Math.floor(offsetY / rowHeight);
  if (row < 0 || row >= totalRows) return null;
  const { colLefts, colRights, totalWidth } = layout;
  if (offsetX >= totalWidth) return null;
  if (colLefts.length === 0 || offsetX < colLefts[0]!) return { row, col: -1 };
  let lo = 0;
  let hi = colLefts.length - 1;
  while (lo <= hi) {
    const mid = (lo + hi) >> 1;
    if (offsetX < colLefts[mid]!) hi = mid - 1;
    else if (offsetX >= colRights[mid]!) lo = mid + 1;
    else return { row, col: mid };
  }
  return { row, col: -1 };
}

export interface TableThemeProbes {
  field: HTMLElement | null;
  readonly: HTMLElement | null;
  index: HTMLElement | null;
  tokens: HTMLElement | null;
}

export function readTableTheme(probes: TableThemeProbes, measureCtx: CanvasRenderingContext2D | null): TableTheme | null {
  const { field, readonly: ro, index, tokens } = probes;
  if (!field || !ro || !index || !tokens) return null;
  const view = field.ownerDocument.defaultView;
  if (!view) return null;
  const fieldStyle = view.getComputedStyle(field);
  const readonlyStyle = view.getComputedStyle(ro);
  const indexStyle = view.getComputedStyle(index);
  const tokensStyle = view.getComputedStyle(tokens);

  const fieldFont = `${fieldStyle.fontWeight} ${fieldStyle.fontSize} ${fieldStyle.fontFamily}`;
  const indexFont = `${indexStyle.fontWeight} ${indexStyle.fontSize} ${indexStyle.fontFamily}`;
  const textPadLeft = parsePx(fieldStyle.borderLeftWidth, 1) + parsePx(fieldStyle.paddingLeft, 8);
  const textPadRight = parsePx(fieldStyle.borderRightWidth, 1) + parsePx(fieldStyle.paddingRight, 8);
  let maxCharWidth = 10;
  let fieldBaselineOffset = 4.5;
  let indexBaselineOffset = 4.0;
  if (measureCtx) {
    measureCtx.textBaseline = "alphabetic";
    measureCtx.font = fieldFont;
    const fm = measureCtx.measureText("0");
    maxCharWidth = Math.max(fm.width, measureCtx.measureText("W").width, 4);
    if (Number.isFinite(fm.fontBoundingBoxAscent) && Number.isFinite(fm.fontBoundingBoxDescent)) {
      fieldBaselineOffset = (fm.fontBoundingBoxAscent - fm.fontBoundingBoxDescent) * 0.5;
    } else if (Number.isFinite(fm.actualBoundingBoxAscent)) {
      fieldBaselineOffset = fm.actualBoundingBoxAscent * 0.5;
    }
    measureCtx.font = indexFont;
    const im = measureCtx.measureText("0");
    if (Number.isFinite(im.fontBoundingBoxAscent) && Number.isFinite(im.fontBoundingBoxDescent)) {
      indexBaselineOffset = (im.fontBoundingBoxAscent - im.fontBoundingBoxDescent) * 0.5;
    } else if (Number.isFinite(im.actualBoundingBoxAscent)) {
      indexBaselineOffset = im.actualBoundingBoxAscent * 0.5;
    }
  }

  return {
    fieldBg: fieldStyle.backgroundColor,
    fieldBorder: fieldStyle.borderTopColor,
    fieldText: fieldStyle.color,
    fieldFont,
    fieldHeight: parsePx(fieldStyle.height, 26),
    fieldRadius: parsePx(fieldStyle.borderTopLeftRadius, 5),
    textPadLeft,
    textPadRight,
    fieldBaselineOffset,
    indexBaselineOffset,
    readonlyBg: readonlyStyle.backgroundColor,
    readonlyBorder: readonlyStyle.borderTopColor,
    readonlyText: readonlyStyle.color,
    indexFont,
    indexColor: indexStyle.color,
    accent: tokensStyle.color,
    hoverRowBg: tokensStyle.backgroundColor,
    danger: tokensStyle.borderTopColor,
    warning: tokensStyle.borderBottomColor,
    bgSecondary: tokensStyle.borderLeftColor,
    gutterPx: parsePx(tokensStyle.paddingLeft, 34),
    paddingInlinePx: parsePx(tokensStyle.paddingRight, 16),
    headHeightPx: parsePx(tokensStyle.paddingTop, 26),
    paddingBlockPx: parsePx(tokensStyle.paddingBottom, 14),
    maxCharWidth,
  };
}
