// Pure Canvas2D renderer and geometry helpers for TableSection.vue.
// Keeps a quantized backing store and a cached 1-row background strip so 60–75 Hz cell streaming
// and panel divider resizing never allocate canvases or touch per-cell DOM nodes.

export const CanvasQuant = 256;
export const MaxFullCanvasWidth = 4096;

function parsePx(value, fallback = 0) {
  const parsed = Number.parseFloat(value);
  return Number.isFinite(parsed) ? parsed : fallback;
}

export function quantizeUp(value, step = CanvasQuant) {
  return Math.max(step, Math.ceil(Math.max(1, value) / step) * step);
}

export function computeCanvasWindow(
  totalRows,
  rowHeight,
  scrollerHeight,
  scrollTop,
  bodyOffsetTop,
  overscanRows = 2,
  quantStep = CanvasQuant,
) {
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

export function computeColumnLayout(gutterPx, indexWidth, colWidths, columnGap, paddingInlinePx) {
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

export function hitTestCell(offsetX, offsetY, layout, rowHeight, totalRows) {
  if (!layout || totalRows <= 0 || rowHeight <= 0 || offsetY < 0 || offsetX < 0) return null;
  const row = Math.floor(offsetY / rowHeight);
  if (row < 0 || row >= totalRows) return null;
  const { colLefts, colRights, totalWidth } = layout;
  if (offsetX >= totalWidth) return null;
  if (colLefts.length === 0 || offsetX < colLefts[0]) return { row, col: -1 };
  // Binary search across sorted column spans.
  let lo = 0;
  let hi = colLefts.length - 1;
  while (lo <= hi) {
    const mid = (lo + hi) >> 1;
    if (offsetX < colLefts[mid]) hi = mid - 1;
    else if (offsetX >= colRights[mid]) lo = mid + 1;
    else return { row, col: mid };
  }
  return { row, col: -1 };
}

export function readTableTheme(probes, measureCtx) {
  const { field, readonly, index, tokens } = probes;
  if (!field || !readonly || !index || !tokens) return null;
  const view = field.ownerDocument.defaultView;
  const fieldStyle = view.getComputedStyle(field);
  const readonlyStyle = view.getComputedStyle(readonly);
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

function drawRoundedRect(ctx, x, y, w, h, r) {
  if (w <= 0 || h <= 0) return;
  const radius = Math.min(r, w * 0.5, h * 0.5);
  ctx.beginPath();
  if (typeof ctx.roundRect === "function") {
    ctx.roundRect(x, y, w, h, radius);
  } else {
    ctx.moveTo(x + radius, y);
    ctx.arcTo(x + w, y, x + w, y + h, radius);
    ctx.arcTo(x + w, y + h, x, y + h, radius);
    ctx.arcTo(x, y + h, x, y, radius);
    ctx.arcTo(x, y, x + w, y, radius);
    ctx.closePath();
  }
}

function truncateText(ctx, text, maxW, maxCharWidth) {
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

export function createTableCanvasRenderer(canvas) {
  const ctx = canvas.getContext("2d", { alpha: true });
  const rowBgCanvas = canvas.ownerDocument.createElement("canvas");
  const rowBgCtx = rowBgCanvas.getContext("2d", { alpha: true });

  let allocW = 0;
  let allocH = 0;
  let allocDpr = 0;
  let bgKey = "";
  let bgStripWidth = 0;

  function ensureSize(targetW, targetH, dpr) {
    const needResize = targetW > allocW || targetH > allocH || dpr !== allocDpr;
    if (!needResize) return false;
    allocW = Math.max(allocW, quantizeUp(targetW, CanvasQuant));
    allocH = Math.max(allocH, quantizeUp(targetH, CanvasQuant));
    if (dpr !== allocDpr) {
      allocW = quantizeUp(targetW, CanvasQuant);
      allocH = quantizeUp(targetH, CanvasQuant);
    }
    allocDpr = dpr;
    canvas.width = Math.round(allocW * dpr);
    canvas.height = Math.round(allocH * dpr);
    canvas.style.width = `${allocW}px`;
    canvas.style.height = `${allocH}px`;
    return true;
  }

  function ensureRowBg(layout, columns, colTypes, editableFlags, hasData, rowHeight, theme, dpr) {
    const stripW = Math.max(1, Math.ceil(layout.totalWidth));
    const keyParts = [
      stripW,
      rowHeight,
      dpr,
      hasData ? 1 : 0,
      theme.fieldBg,
      theme.fieldBorder,
      theme.readonlyBg,
      theme.readonlyBorder,
      theme.fieldHeight,
      theme.fieldRadius,
      layout.indexLeft,
      layout.indexWidth,
    ];
    for (let c = 0; c < columns.length; ++c) {
      keyParts.push(
        layout.colLefts[c],
        layout.colRights[c],
        columns[c]?.readable ? 1 : 0,
        editableFlags[c] ? 1 : 0,
        colTypes[c] ?? "",
      );
    }
    const nextKey = keyParts.join("|");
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
    const radius = theme.fieldRadius;

    for (let c = 0; c < columns.length; ++c) {
      const x = layout.colLefts[c];
      const w = layout.colRights[c] - x;
      if (w <= 2) continue;
      const readable = Boolean(columns[c]?.readable);
      const editable = editableFlags[c];
      const type = colTypes[c];
      if (readable && hasData && editable && type === "bool") continue;
      const isEditableField = readable && hasData && editable && Boolean(type);
      rowBgCtx.fillStyle = isEditableField ? theme.fieldBg : theme.readonlyBg;
      rowBgCtx.strokeStyle = isEditableField ? theme.fieldBorder : theme.readonlyBorder;
      drawRoundedRect(rowBgCtx, x + 0.5, boxY + 0.5, w - 1, boxH - 1, radius);
      rowBgCtx.fill();
      rowBgCtx.stroke();
    }
  }

  function draw(params) {
    if (!ctx) return;
    const {
      total,
      rowHeight,
      canvasOffsetY,
      drawOffsetX,
      visibleHeight,
      visibleWidth,
      scrollLeft,
      firstRow,
      lastRow,
      layout,
      columns,
      colTypes,
      editableFlags,
      hasData,
      theme,
      dpr,
      hoverRow,
      focusedRow = -1,
      activeOverlayCell,
      error,
      previewRow,
      readCell,
      isPreview,
      isColorColumn,
      formatValue,
      hexColor,
    } = params;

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

    const viewLeft = scrollLeft - 4;
    const viewRight = scrollLeft + visibleWidth + 4;
    let cFrom = 0;
    let cTo = columns.length - 1;
    while (cFrom < columns.length && layout.colRights[cFrom] < viewLeft) ++cFrom;
    while (cTo >= cFrom && layout.colLefts[cTo] > viewRight) --cTo;

    const rFrom = Math.max(0, firstRow);
    const rTo = Math.min(total - 1, lastRow);
    const boxH = Math.min(rowHeight - 2, theme.fieldHeight);
    const boxYOffset = Math.round((rowHeight - boxH) * 0.5);
    const boxCenterYOffset = boxYOffset + boxH * 0.5;
    const radius = theme.fieldRadius;
    const textPadLeft = theme.textPadLeft ?? 9;
    const textPadRight = theme.textPadRight ?? 9;
    const fieldBase = theme.fieldBaselineOffset ?? 4.5;
    const indexBase = theme.indexBaselineOffset ?? 4.0;
    const indexCenterX = layout.indexLeft + layout.indexWidth * 0.5;
    const bgSrcW = bgStripWidth;
    const bgSrcH = rowHeight;
    const bgPxW = rowBgCanvas.width;
    const bgPxH = rowBgCanvas.height;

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

      if (bgPxW > 0 && bgPxH > 0) {
        ctx.drawImage(rowBgCanvas, 0, 0, bgPxW, bgPxH, 0, y, bgSrcW, bgSrcH);
      }

      ctx.font = theme.indexFont;
      ctx.fillStyle = theme.indexColor;
      ctx.textAlign = "center";
      ctx.fillText(String(r), indexCenterX, y + rowHeight * 0.5 + indexBase);

      ctx.font = theme.fieldFont;
      ctx.textAlign = "left";

      for (let c = cFrom; c <= cTo; ++c) {
        const x = layout.colLefts[c];
        const w = layout.colRights[c] - x;
        if (w <= 2) continue;

        const boxY = y + boxYOffset;
        if (activeOverlayCell && activeOverlayCell.row === r && activeOverlayCell.col === c) {
          ctx.clearRect(x, boxY, w, boxH);
          if (rowHighlighted) {
            ctx.fillStyle = theme.hoverRowBg;
            ctx.fillRect(x, boxY, w, boxH);
          }
          continue;
        }

        const column = columns[c];
        const readable = Boolean(column?.readable);
        const editable = editableFlags[c];
        const type = colTypes[c];
        const isInvalid = error?.row === r && error?.column === c;
        const isRevertPreview = previewRow === r && isPreview(r, c);

        if (!readable) {
          ctx.fillStyle = theme.readonlyText;
          ctx.fillText("—", x + textPadLeft, y + boxCenterYOffset + fieldBase);
        } else if (!hasData) {
          // Empty placeholder box already blitted from rowBgCanvas.
        } else if (editable && type === "bool") {
          const checked = Boolean(readCell(r, c));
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
          continue;
        } else if (editable && isColorColumn(c, r)) {
          const val = readCell(r, c);
          const color = hexColor(val) ?? "";
          const swatchW = Math.min(28, Math.max(0, w - 4));
          if (swatchW > 4) {
            // Paint over the left portion of the blitted box so the swatch stands cleanly beside the text field.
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
            ctx.strokeStyle = isInvalid ? theme.danger : isRevertPreview ? theme.warning : theme.fieldBorder;
            drawRoundedRect(ctx, x + 0.5, boxY + 0.5, swatchW - 1, boxH - 1, radius);
            ctx.stroke();
          }
          const textLeft = x + swatchW + 6;
          const textW = w - (swatchW + 6);
          if (textW > 2) {
            ctx.fillStyle = theme.fieldBg;
            drawRoundedRect(ctx, textLeft + 0.5, boxY + 0.5, textW - 1, boxH - 1, radius);
            ctx.fill();
            ctx.strokeStyle = isInvalid ? theme.danger : isRevertPreview ? theme.warning : theme.fieldBorder;
            ctx.stroke();
            const str = val == null ? "" : String(val);
            const clipped = truncateText(ctx, str, textW - textPadLeft - textPadRight, theme.maxCharWidth);
            if (clipped) {
              ctx.fillStyle = theme.fieldText;
              ctx.fillText(clipped, textLeft + textPadLeft, y + boxCenterYOffset + fieldBase);
            }
          }
          continue;
        } else {
          const val = readCell(r, c);
          const text = val === undefined ? "" : formatValue(val, type);
          const maxTextW = w - textPadLeft - textPadRight;
          const clipped = truncateText(ctx, text, maxTextW, theme.maxCharWidth);
          if (clipped) {
            ctx.fillStyle = editable && type ? theme.fieldText : theme.readonlyText;
            ctx.fillText(clipped, x + textPadLeft, y + boxCenterYOffset + fieldBase);
          }
        }

        if (isInvalid || isRevertPreview) {
          ctx.strokeStyle = isInvalid ? theme.danger : theme.warning;
          drawRoundedRect(ctx, x + 0.5, boxY + 0.5, w - 1, boxH - 1, radius);
          ctx.stroke();
        }
      }
    }
  }

  return { draw };
}
