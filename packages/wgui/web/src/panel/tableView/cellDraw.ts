import type { LatticeValue } from "../../../packages/lattice-sdk/src/index.ts";
import type { TableTheme } from "./types.ts";

export function drawRoundedRect(ctx: CanvasRenderingContext2D, x: number, y: number, w: number, h: number, r: number): void {
  if (w <= 0 || h <= 0) return;
  const radius = Math.min(r, w * 0.5, h * 0.5);
  ctx.beginPath();
  if (typeof ctx.roundRect === "function") {
    ctx.roundRect(x, y, w, h, radius);
    return;
  }
  ctx.moveTo(x + radius, y);
  ctx.arcTo(x + w, y, x + w, y + h, radius);
  ctx.arcTo(x + w, y + h, x, y + h, radius);
  ctx.arcTo(x, y + h, x, y, radius);
  ctx.arcTo(x, y, x + w, y, radius);
  ctx.closePath();
}

export function truncateText(ctx: CanvasRenderingContext2D, text: string, maxW: number, maxCharWidth: number): string {
  if (!text || maxW <= 0) return "";
  if (text.length * maxCharWidth <= maxW) return text;
  if (ctx.measureText(text).width <= maxW) return text;
  const ellipsis = "…";
  const ellipsisW = ctx.measureText(ellipsis).width;
  if (ellipsisW >= maxW) return "";
  let lo = 0;
  let hi = text.length;
  while (lo < hi) {
    const mid = (lo + hi + 1) >> 1;
    if (ctx.measureText(text.slice(0, mid)).width + ellipsisW <= maxW) lo = mid;
    else hi = mid - 1;
  }
  return lo > 0 ? text.slice(0, lo) + ellipsis : "";
}

export function drawBoolCell(
  ctx: CanvasRenderingContext2D,
  x: number,
  y: number,
  w: number,
  rowHeight: number,
  checked: boolean,
  theme: TableTheme,
  isInvalid: boolean,
  isRevertPreview: boolean,
): void {
  const size = 14;
  const cx = Math.round(x + (w - size) * 0.5);
  const cy = Math.round(y + (rowHeight - size) * 0.5);
  drawRoundedRect(ctx, cx + 0.5, cy + 0.5, size - 1, size - 1, 3);
  ctx.fillStyle = checked ? theme.accent : theme.fieldBg;
  ctx.fill();
  ctx.strokeStyle = checked ? theme.accent : theme.fieldBorder;
  ctx.stroke();
  if (checked) {
    ctx.beginPath();
    ctx.strokeStyle = theme.bgSecondary;
    ctx.lineWidth = 1.8;
    ctx.moveTo(cx + 3.2, cy + 7.2);
    ctx.lineTo(cx + 5.8, cy + 10.0);
    ctx.lineTo(cx + 10.8, cy + 4.2);
    ctx.stroke();
    ctx.lineWidth = 1;
  }
  if (isInvalid || isRevertPreview) {
    ctx.strokeStyle = isInvalid ? theme.danger : theme.warning;
    drawRoundedRect(ctx, cx - 1.5, cy - 1.5, size + 3, size + 3, 4);
    ctx.stroke();
  }
}

export interface ColorCellArgs {
  ctx: CanvasRenderingContext2D;
  x: number;
  y: number;
  w: number;
  boxY: number;
  boxH: number;
  textY: number;
  val: LatticeValue | undefined;
  color: string;
  theme: TableTheme;
  rowHighlighted: boolean;
  isInvalid: boolean;
  isRevertPreview: boolean;
}

export function drawColorCell(args: ColorCellArgs): void {
  const { ctx, x, w, boxY, boxH, textY, val, color, theme, rowHighlighted, isInvalid, isRevertPreview } = args;
  const radius = theme.fieldRadius;
  const swatchW = Math.min(28, Math.max(0, w - 4));
  const border = isInvalid ? theme.danger : isRevertPreview ? theme.warning : theme.fieldBorder;
  if (swatchW > 4) {
    ctx.clearRect(x, boxY, Math.min(swatchW + 6, w), boxH);
    if (rowHighlighted) {
      ctx.fillStyle = theme.hoverRowBg;
      ctx.fillRect(x, boxY, Math.min(swatchW + 6, w), boxH);
    }
    if (color) {
      ctx.fillStyle = color;
      drawRoundedRect(ctx, x + 2, boxY + 2, swatchW - 4, boxH - 4, Math.max(1, radius - 2));
      ctx.fill();
    }
    ctx.strokeStyle = theme.bgSecondary;
    ctx.lineWidth = 2;
    drawRoundedRect(ctx, x + 1.5, boxY + 1.5, swatchW - 3, boxH - 3, Math.max(1, radius - 1));
    ctx.stroke();
    ctx.lineWidth = 1;
    ctx.strokeStyle = border;
    drawRoundedRect(ctx, x + 0.5, boxY + 0.5, swatchW - 1, boxH - 1, radius);
    ctx.stroke();
  }
  const textLeft = x + swatchW + 6;
  const textW = w - (swatchW + 6);
  if (textW <= 2) return;
  ctx.fillStyle = theme.fieldBg;
  drawRoundedRect(ctx, textLeft + 0.5, boxY + 0.5, textW - 1, boxH - 1, radius);
  ctx.fill();
  ctx.strokeStyle = border;
  ctx.stroke();
  const str = val == null ? "" : String(val);
  const clipped = truncateText(ctx, str, textW - theme.textPadLeft - theme.textPadRight, theme.maxCharWidth);
  if (clipped) {
    ctx.fillStyle = theme.fieldText;
    ctx.fillText(clipped, textLeft + theme.textPadLeft, textY);
  }
}
