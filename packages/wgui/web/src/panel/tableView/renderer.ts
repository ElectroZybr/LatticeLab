import type { LatticeValue } from "../../../packages/lattice-sdk/src/index.ts";
import { drawBoolCell, drawColorCell, drawRoundedRect, truncateText } from "./cellDraw.ts";
import { CanvasQuant, MaxFullCanvasWidth, quantizeUp } from "./geometry.ts";
import type { CellCoord, ColumnLayout, TableColumn, TableError, TableTheme } from "./types.ts";

export interface TableDrawParams {
  total: number;
  rowHeight: number;
  canvasOffsetY: number;
  drawOffsetX: number;
  visibleHeight: number;
  visibleWidth: number;
  scrollLeft: number;
  firstRow: number;
  lastRow: number;
  layout: ColumnLayout | null;
  columns: TableColumn[];
  colTypes: Array<string | null>;
  editableFlags: boolean[];
  hasData: boolean;
  theme: TableTheme | null;
  dpr: number;
  hoverRow: number;
  focusedRow?: number;
  activeOverlayCell: CellCoord | null;
  error: TableError | null;
  previewRow: number | null;
  readCell: (row: number, col: number) => LatticeValue | undefined;
  isPreview: (row: number, col: number) => boolean;
  isColorColumn: (col: number, row: number) => boolean;
  formatValue: (value: LatticeValue | undefined, type: string | null | undefined) => string;
  hexColor: (value: LatticeValue | undefined) => string | null;
}

export interface TableCanvasRenderer {
  draw(params: TableDrawParams): void;
}

export function createTableCanvasRenderer(canvas: HTMLCanvasElement): TableCanvasRenderer {
  const ctx = canvas.getContext("2d", { alpha: true });
  const rowBgCanvas = canvas.ownerDocument.createElement("canvas");
  const rowBgCtx = rowBgCanvas.getContext("2d", { alpha: true });

  let allocW = 0;
  let allocH = 0;
  let allocDpr = 0;
  let bgKey = "";
  let bgStripWidth = 0;

  function ensureSize(targetW: number, targetH: number, dpr: number): void {
    if (targetW <= allocW && targetH <= allocH && dpr === allocDpr) return;
    allocW = dpr !== allocDpr ? quantizeUp(targetW, CanvasQuant) : Math.max(allocW, quantizeUp(targetW, CanvasQuant));
    allocH = dpr !== allocDpr ? quantizeUp(targetH, CanvasQuant) : Math.max(allocH, quantizeUp(targetH, CanvasQuant));
    allocDpr = dpr;
    canvas.width = Math.round(allocW * dpr);
    canvas.height = Math.round(allocH * dpr);
    canvas.style.width = `${allocW}px`;
    canvas.style.height = `${allocH}px`;
  }

  function ensureRowBg(
    layout: ColumnLayout,
    columns: TableColumn[],
    colTypes: Array<string | null>,
    editableFlags: boolean[],
    hasData: boolean,
    rowHeight: number,
    theme: TableTheme,
    dpr: number,
  ): void {
    if (!rowBgCtx) return;
    const stripW = Math.max(1, Math.ceil(layout.totalWidth));
    const parts: Array<string | number> = [
      stripW, rowHeight, dpr, hasData ? 1 : 0, theme.fieldBg, theme.fieldBorder,
      theme.readonlyBg, theme.readonlyBorder, theme.fieldHeight, theme.fieldRadius, layout.indexLeft, layout.indexWidth,
    ];
    for (let c = 0; c < columns.length; ++c) {
      parts.push(layout.colLefts[c]!, layout.colRights[c]!, columns[c]?.readable ? 1 : 0, editableFlags[c] ? 1 : 0, colTypes[c] ?? "");
    }
    const nextKey = parts.join("|");
    if (nextKey === bgKey && bgStripWidth === stripW) return;
    bgKey = nextKey;
    bgStripWidth = stripW;

    rowBgCanvas.width = Math.round(stripW * dpr);
    rowBgCanvas.height = Math.round(rowHeight * dpr);
    rowBgCtx.setTransform(dpr, 0, 0, dpr, 0, 0);
    rowBgCtx.clearRect(0, 0, stripW, rowHeight);
    rowBgCtx.lineWidth = 1;

    const boxH = Math.min(rowHeight - 2, theme.fieldHeight);
    const boxY = Math.round((rowHeight - boxH) * 0.5);
    for (let c = 0; c < columns.length; ++c) {
      const x = layout.colLefts[c]!;
      const w = layout.colRights[c]! - x;
      if (w <= 2) continue;
      const readable = Boolean(columns[c]?.readable);
      const editable = Boolean(editableFlags[c]);
      const type = colTypes[c];
      if (readable && hasData && editable && type === "bool") continue;
      const isEditableField = readable && hasData && editable && Boolean(type);
      rowBgCtx.fillStyle = isEditableField ? theme.fieldBg : theme.readonlyBg;
      rowBgCtx.strokeStyle = isEditableField ? theme.fieldBorder : theme.readonlyBorder;
      drawRoundedRect(rowBgCtx, x + 0.5, boxY + 0.5, w - 1, boxH - 1, theme.fieldRadius);
      rowBgCtx.fill();
      rowBgCtx.stroke();
    }
  }

  function draw(params: TableDrawParams): void {
    if (!ctx) return;
    const { total, rowHeight, canvasOffsetY, drawOffsetX, visibleHeight, visibleWidth, scrollLeft, firstRow, lastRow,
      layout, columns, colTypes, editableFlags, hasData, theme, dpr, hoverRow, focusedRow = -1, activeOverlayCell,
      error, previewRow, readCell, isPreview, isColorColumn, formatValue, hexColor } = params;

    if (!theme || !layout || total <= 0) {
      ctx.setTransform(1, 0, 0, 1, 0, 0);
      ctx.clearRect(0, 0, canvas.width, canvas.height);
      return;
    }

    const fullMode = layout.totalWidth <= MaxFullCanvasWidth;
    const targetW = fullMode ? Math.ceil(layout.totalWidth) : Math.ceil(visibleWidth + 64);
    const targetH = Math.ceil(visibleHeight);
    ensureSize(targetW, targetH, dpr);
    ensureRowBg(layout, columns, colTypes, editableFlags, hasData, rowHeight, theme, dpr);

    ctx.setTransform(1, 0, 0, 1, 0, 0);
    ctx.clearRect(0, 0, canvas.width, canvas.height);
    ctx.setTransform(dpr, 0, 0, dpr, -drawOffsetX * dpr, 0);

    let cFrom = 0;
    let cTo = columns.length - 1;
    while (cFrom < columns.length && layout.colRights[cFrom]! < scrollLeft - 4) ++cFrom;
    while (cTo >= cFrom && layout.colLefts[cTo]! > scrollLeft + visibleWidth + 4) --cTo;

    const rFrom = Math.max(0, firstRow);
    const rTo = Math.min(total - 1, lastRow);
    const boxH = Math.min(rowHeight - 2, theme.fieldHeight);
    const boxYOffset = Math.round((rowHeight - boxH) * 0.5);
    const textYOffset = boxYOffset + boxH * 0.5 + theme.fieldBaselineOffset;
    const indexCenterX = layout.indexLeft + layout.indexWidth * 0.5;
    ctx.textBaseline = "alphabetic";
    ctx.lineWidth = 1;

    for (let r = rFrom; r <= rTo; ++r) {
      const y = r * rowHeight - canvasOffsetY;
      if (y + rowHeight <= 0 || y >= targetH) continue;
      const rowHighlighted = r === hoverRow || r === focusedRow;
      if (rowHighlighted) {
        ctx.fillStyle = theme.hoverRowBg;
        ctx.fillRect(0, y, layout.totalWidth, rowHeight);
      }
      if (rowBgCanvas.width > 0 && rowBgCanvas.height > 0) {
        ctx.drawImage(rowBgCanvas, 0, 0, rowBgCanvas.width, rowBgCanvas.height, 0, y, bgStripWidth, rowHeight);
      }
      ctx.font = theme.indexFont;
      ctx.fillStyle = theme.indexColor;
      ctx.textAlign = "center";
      ctx.fillText(String(r), indexCenterX, y + rowHeight * 0.5 + theme.indexBaselineOffset);
      ctx.font = theme.fieldFont;
      ctx.textAlign = "left";

      for (let c = cFrom; c <= cTo; ++c) {
        const x = layout.colLefts[c]!;
        const w = layout.colRights[c]! - x;
        if (w <= 2) continue;
        const boxY = y + boxYOffset;
        if (activeOverlayCell && activeOverlayCell.row === r && activeOverlayCell.col === c) {
          ctx.clearRect(x, boxY, w, boxH);
          if (rowHighlighted) { ctx.fillStyle = theme.hoverRowBg; ctx.fillRect(x, boxY, w, boxH); }
          continue;
        }
        const readable = Boolean(columns[c]?.readable);
        const editable = Boolean(editableFlags[c]);
        const type = colTypes[c] ?? null;
        const isInvalid = error?.row === r && error?.column === c;
        const isRevertPreview = previewRow === r && isPreview(r, c);
        if (!readable) {
          ctx.fillStyle = theme.readonlyText;
          ctx.fillText("—", x + theme.textPadLeft, y + textYOffset);
        } else if (hasData && editable && type === "bool") {
          drawBoolCell(ctx, x, y, w, rowHeight, Boolean(readCell(r, c)), theme, isInvalid, isRevertPreview);
          continue;
        } else if (hasData && editable && isColorColumn(c, r)) {
          const val = readCell(r, c);
          drawColorCell({ ctx, x, y, w, boxY, boxH, textY: y + textYOffset, val, color: hexColor(val) ?? "", theme, rowHighlighted, isInvalid, isRevertPreview });
          continue;
        } else if (hasData) {
          const val = readCell(r, c);
          const text = val === undefined ? "" : formatValue(val, type);
          const clipped = truncateText(ctx, text, w - theme.textPadLeft - theme.textPadRight, theme.maxCharWidth);
          if (clipped) {
            ctx.fillStyle = editable && type ? theme.fieldText : theme.readonlyText;
            ctx.fillText(clipped, x + theme.textPadLeft, y + textYOffset);
          }
        }
        if (isInvalid || isRevertPreview) {
          ctx.strokeStyle = isInvalid ? theme.danger : theme.warning;
          drawRoundedRect(ctx, x + 0.5, boxY + 0.5, w - 1, boxH - 1, theme.fieldRadius);
          ctx.stroke();
        }
      }
    }
  }

  return { draw };
}
