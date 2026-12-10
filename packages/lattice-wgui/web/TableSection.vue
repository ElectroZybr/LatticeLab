<script setup>
// The rows of a table node (Lattice::exportTable) as rows of the inspector: the panel scrolls them with the rest,
// a single quantized Canvas2D surface streams visible cells directly from typed arrays at display refresh rate, and
// at most one active DOM cell overlay and one keyboard-navigation anchor row stay mounted.
import { Lock, Unlock } from "lucide-vue-next";
import { computed, nextTick, onBeforeUnmount, onMounted, ref, shallowRef, watch } from "vue";
import { client, formatValue, hexColor, themeVersion, useLocale } from "wgui";
import { overrides, revertRow } from "./config.js";
import ParamEditor from "./controls/ParamEditor.vue";
import {
  CanvasQuant,
  computeCanvasWindow,
  computeColumnLayout,
  createTableCanvasRenderer,
  hitTestCell,
  MaxFullCanvasWidth,
  quantizeUp,
  readTableTheme,
} from "./tableCanvas.js";

const props = defineProps({ node: Number, table: Object, focused: Number, tabStop: Number });
const emit = defineEmits(["rows"]); // the row count, for the inspector's navigation
const { t } = useLocale("lattice-wgui", "inspector");

const RowHeight = 30; // a field and a gap: fields of neighbouring rows do not touch
const Overscan = 4;
const CanvasOverscan = 2;
const PollMs = 400;
const MaxWidth = 320; // px
const MinWidth = 32; // px, the narrowest column
const FieldChrome = 20;
const Swatch = 28 + 6;
const VectorGap = 4;
const Checkbox = 20;
const ColumnGap = 3; // px, as in the stylesheet
const EmptyRules = Object.freeze({});

// BinaryColumnType codes from Lattice::BinaryColumnType.
const BinNull = 0;
const BinF32 = 1;
const BinF64 = 2;
const BinI32 = 3;
const BinU32 = 4;
const BinI64 = 5;
const BinBool = 6;
const BinRgba8 = 7;
const BinUtf8 = 8;

const utf8Decoder = new TextDecoder();

const body = ref(null);
const frame = ref(null);
const canvasWrapEl = ref(null);
const canvasEl = ref(null);
const probe = ref(null); // a hidden field and a header label: the fonts the widths are measured in
const probeLabel = ref(null);
const probeField = ref(null);
const probeReadonly = ref(null);
const probeIndex = ref(null);
const probeTokens = ref(null);
const total = ref(0);
const start = ref(0); // the first row near the view
const count = ref(0);
const hasData = ref(false);
const colKinds = shallowRef([]); // BinaryColumnType when known from binary stream
const types = shallowRef([]);
const widths = shallowRef([]); // px per column, only grows while the node is shown
const error = ref(null);
const previewRow = ref(null);
const hoverRow = ref(-1);
const pendingAnchorRow = ref(null);
const anchorRowFocused = ref(false);
const hovered = ref(null); // { row, col }
const editing = ref(null); // { row, col }
const gestureCell = ref(null); // { row, col }
const columns = computed(() => props.table?.columns ?? []);
const tableLocked = computed(() => Boolean(props.table?.locked));
const canToggleLock = computed(() => props.table?.setExport !== undefined);
const cellEditable = (column) => Boolean(column?.editable && !tableLocked.value);
const editableFlags = computed(() => columns.value.map((col) => cellEditable(col)));
watch(tableLocked, (locked) => {
  if (locked) editing.value = null;
  scheduleDraw();
});
async function toggleTableLock() {
  if (!canToggleLock.value) return;
  try {
    await client.request("setLock", { id: props.table.setExport, locked: !tableLocked.value });
  } catch (failure) {
    error.value = { message: failure?.message || String(failure) };
  }
}

let scroller = null;
let latest = 0;
let timer = null;
let resize = null;
let gestureSeq = 0;
let editGesture = null;
let inFlight = false;
let pendingLoad = false;
let loadedStart = -1;
let loadedCount = -1;
let alive = true;
let stream = null;
let streamSupported = true;
let pendingBinary = null;
let binaryRaf = 0;
let drawRaf = 0;
let renderer = null;
let latestBinary = null; // { firstRow, rowCount, colTypes, cols }
let jsonRows = new Map(); // row -> values[] (fallback for non-binary tables or edits)
let lastScrollerHeight = -1;
let lastScrollerWidth = -1;
let lastScrollTop = 0;
let lastScrollLeft = 0;
let lastWrapX = 0;
let lastWrapY = 0;
let lastWrapH = -1;
let lastWrapW = "";
let bodyOffsetTop = -1;
let cachedTableTheme = null;
let configuredStart = -1;
let configuredCount = -1;
let displayHz = 60;
let hzProbeRaf = 0;

function sameCell(a, row, col) {
  return a !== null && a.row === row && a.col === col;
}

function startGesture(row, col) {
  if (!editGesture) editGesture = `g:table:${props.node}:${++gestureSeq}`;
  gestureCell.value = { row, col };
}

function endGesture(row, col) {
  editGesture = null;
  if (!sameCell(gestureCell.value, row, col)) return;
  gestureCell.value = null;
  const doc = body.value?.ownerDocument;
  const active = doc?.activeElement;
  const cellEl = body.value?.querySelector(`[data-table-row="${row}"] [data-table-col="${col}"]`);
  if (!sameCell(editing.value, row, col) || cellEl?.contains(active)) return;
  if (cellEl && active === doc.body) finishCell(row, col);
  else editing.value = null;
}

function hasRowData(row) {
  if (row < 0) return false;
  if (latestBinary && row >= latestBinary.firstRow && row < latestBinary.firstRow + latestBinary.rowCount) return true;
  return jsonRows.has(row);
}

function formatRgba8(bytes, idx) {
  const off = idx * 4;
  const r = bytes[off].toString(16).padStart(2, "0");
  const g = bytes[off + 1].toString(16).padStart(2, "0");
  const b = bytes[off + 2].toString(16).padStart(2, "0");
  const a = bytes[off + 3];
  return a === 255 ? `#${r}${g}${b}` : `#${r}${g}${b}${a.toString(16).padStart(2, "0")}`;
}

function readBinaryCell(colData, kind, idx) {
  if (!colData) return undefined;
  switch (kind) {
  case BinF32:
  case BinF64:
  case BinI32:
  case BinU32:
    return colData[idx];
  case BinI64:
    return Number(colData[idx]);
  case BinBool:
    return colData[idx] !== 0;
  case BinRgba8:
    return formatRgba8(colData, idx);
  case BinUtf8: {
    const startOff = colData.offsets[idx];
    const endOff = colData.offsets[idx + 1];
    return utf8Decoder.decode(new Uint8Array(colData.buffer, colData.bytesStart + startOff, endOff - startOff));
  }
  default:
    return undefined;
  }
}

function cellValue(row, column) {
  if (row < 0) return undefined;
  if (isPreview(row, column)) return rowOverrides(row)[columns.value[column].name];
  if (latestBinary && row >= latestBinary.firstRow && row < latestBinary.firstRow + latestBinary.rowCount) {
    const idx = row - latestBinary.firstRow;
    return readBinaryCell(latestBinary.cols[column], latestBinary.colTypes[column], idx);
  }
  return jsonRows.get(row)?.[column];
}

function isEditableNonBool(row, col) {
  if (row < 0 || col < 0 || row >= total.value) return false;
  const column = columns.value[col];
  return Boolean(cellEditable(column) && types.value[col] && types.value[col] !== "bool" && hasRowData(row));
}

function onBodyPointerMove(event) {
  if (gestureCell.value) return;
  const target = event.target;
  if (target?.closest?.(".table-active-cell")) return;
  if (target?.closest?.(".table-revert")) {
    if (hovered.value) hovered.value = null;
    if (hoverRow.value !== -1) {
      hoverRow.value = -1;
      scheduleDraw();
    }
    return;
  }
  if (target !== body.value) return;
  const hit = hitTestCell(event.offsetX, event.offsetY, columnLayout.value, RowHeight, total.value);
  if (!hit) {
    if (hoverRow.value !== -1) {
      hoverRow.value = -1;
      scheduleDraw();
    }
    if (hovered.value) hovered.value = null;
    body.value.style.cursor = "";
    body.value.removeAttribute("title");
    return;
  }
  if (hoverRow.value !== hit.row) {
    hoverRow.value = hit.row;
    scheduleDraw();
  }
  if (hit.col < 0) {
    if (hovered.value) hovered.value = null;
    body.value.style.cursor = "";
    body.value.removeAttribute("title");
    return;
  }
  const col = hit.col;
  const column = columns.value[col];
  const colType = types.value[col];
  if (column?.type) body.value.title = column.type;
  else body.value.removeAttribute("title");

  if (isEditableNonBool(hit.row, col)) {
    body.value.style.cursor = (colType === "float" || colType === "int") ? "ew-resize" : isColorColumn(col, hit.row) ? "pointer" : "text";
    if (!sameCell(hovered.value, hit.row, col)) hovered.value = { row: hit.row, col };
  } else {
    body.value.style.cursor = (cellEditable(column) && colType === "bool" && hasRowData(hit.row)) ? "pointer" : "";
    if (hovered.value) hovered.value = null;
  }
}

function onBodyPointerLeave(event) {
  if (gestureCell.value) return;
  if (event.relatedTarget && body.value?.contains(event.relatedTarget)) return;
  if (hoverRow.value !== -1) {
    hoverRow.value = -1;
    scheduleDraw();
  }
  if (hovered.value) hovered.value = null;
  if (body.value) {
    body.value.style.cursor = "";
    body.value.removeAttribute("title");
  }
}

function focusAnchorCell(row, col) {
  pendingAnchorRow.value = row;
  void nextTick(() => {
    const selector = col >= 0
      ? `.table-row-anchor[data-table-row="${row}"] [data-focus-slot="col:${col}"]`
      : `.table-row-anchor[data-table-row="${row}"]`;
    const el = body.value?.querySelector(selector);
    el?.focus({ preventScroll: true });
    pendingAnchorRow.value = null;
  });
}

function focusActiveControl(col, openPalette = false) {
  void nextTick(() => {
    const cellEl = body.value?.querySelector(`.table-active-cell[data-table-col="${col}"]`);
    const control = cellEl?.querySelector(openPalette ? "button.swatch" : 'input:not([type="hidden"]), button:not(.swatch)');
    if (!control) return;
    control.dataset.focusSlot = cellFocusSlot(col, control);
    control.focus({ preventScroll: true });
    if (openPalette) control.click();
    else control.select?.();
  });
}

function onBodyClick(event) {
  if (event.target !== body.value) return;
  const hit = hitTestCell(event.offsetX, event.offsetY, columnLayout.value, RowHeight, total.value);
  if (!hit || hit.col < 0) return;
  const { row, col } = hit;
  const column = columns.value[col];
  if (cellEditable(column) && types.value[col] === "bool" && hasRowData(row)) {
    void commit(row, col, !Boolean(cellValue(row, col)));
    focusAnchorCell(row, col);
    return;
  }
  if (isEditableNonBool(row, col)) {
    editing.value = { row, col };
    focusActiveControl(col, false);
    return;
  }
  focusAnchorCell(row, col);
}

function onCellPointerDown(row, col) {
  if (!isEditableNonBool(row, col)) return;
  editing.value = { row, col };
}

function cellFocusSlot(col, control) {
  return `col:${col}${control.matches("button.swatch") ? ":swatch" : ""}`;
}

function onCellFocusIn(event, row, col) {
  if (row < 0) return;
  if (event.target.matches('.table-cell-value, .table-color-trigger, input[type="checkbox"]')) return;
  event.target.dataset.focusSlot = cellFocusSlot(col, event.target);
  editing.value = { row, col };
}

function onCellFocusOut(event, row, col) {
  if (event.currentTarget?.contains(event.relatedTarget)) return;
  if (sameCell(gestureCell.value, row, col)) return;
  if (sameCell(editing.value, row, col)) editing.value = null;
}

function activateCell(row, col, triggerEl) {
  if (row < 0) return;
  const column = columns.value[col];
  if (!cellEditable(column) || !types.value[col] || types.value[col] === "bool" || !hasRowData(row)) return;
  const openPalette = triggerEl.matches(".table-color-trigger");
  const rowEl = triggerEl?.closest?.("[data-table-row]");
  if (rowEl && triggerEl?.ownerDocument?.activeElement === triggerEl) rowEl.focus({ preventScroll: true });
  editing.value = { row, col };
  focusActiveControl(col, openPalette);
}

function onCellButtonKeydown(event, row, col) {
  if (event.altKey || event.ctrlKey || event.metaKey) return;
  if (event.key !== "Enter" && event.key !== " ") return;
  event.preventDefault();
  event.stopPropagation();
  activateCell(row, col, event.currentTarget);
}

function finishCell(row, col) {
  const anchorEl = body.value?.querySelector(`.table-row-anchor[data-table-row="${row}"]`);
  // Moving focus off the input commits the draft via blur before its editor is unmounted.
  if (anchorEl) anchorEl.focus({ preventScroll: true });
  else body.value?.ownerDocument?.activeElement?.blur?.();
  editing.value = null;
  if (sameCell(hovered.value, row, col)) hovered.value = null;
  focusAnchorCell(row, col);
}

function onCellEditorKeydown(event, row, col) {
  if (event.key !== "Enter" || !event.target?.matches?.('input[type="text"]')) return;
  if (!sameCell(editing.value, row, col)) return;
  event.preventDefault();
  event.stopPropagation();
  finishCell(row, col);
}

function onCellEditorEscape(event, row, col) {
  if (!sameCell(editing.value, row, col)) return;
  event.preventDefault();
  event.stopPropagation();
  editing.value = null;
  if (sameCell(hovered.value, row, col)) hovered.value = null;
  focusAnchorCell(row, col);
}

function onAnchorFocusIn(event) {
  if (hovered.value) hovered.value = null;
  const wholeRow = event.target === event.currentTarget;
  if (anchorRowFocused.value !== wholeRow) {
    anchorRowFocused.value = wholeRow;
    scheduleDraw();
  }
}

function onAnchorFocusOut(event) {
  if (event.currentTarget?.contains(event.relatedTarget)) return;
  if (anchorRowFocused.value) {
    anchorRowFocused.value = false;
    scheduleDraw();
  }
}

function rowOverrides(row) {
  return row >= 0 ? (overrides.tables.get(props.node)?.get(row) ?? null) : null;
}

function isPreview(row, column) {
  if (row < 0 || previewRow.value !== row) return false;
  const rowMap = rowOverrides(row);
  return Boolean(rowMap && Object.hasOwn(rowMap, columns.value[column]?.name));
}

function isColorColumn(c, row) {
  if (colKinds.value[c] === BinRgba8) return true;
  if (types.value[c] !== "string") return false;
  return Boolean(hexColor(cellValue(row, c)));
}

function revertTitle(row) {
  const rowMap = rowOverrides(row);
  if (!rowMap) return "";
  const list = [];
  columns.value.forEach((col, idx) => {
    if (Object.hasOwn(rowMap, col.name)) list.push(`${col.name}: ${formatValue(rowMap[col.name], types.value[idx])}`);
  });
  return t("table.revert", { values: list.join(" · ") });
}

async function revert(row) {
  try {
    await revertRow(props.node, row);
    previewRow.value = null;
    error.value = null;
    if (!streamSupported) await load();
    else scheduleDraw();
  } catch (failure) {
    error.value = { row, column: 0, message: failure.message };
  }
}

const indexWidth = computed(() => {
  const digits = String(Math.max(total.value - 1, 0));
  const fonts = cachedFonts ?? readFonts();
  if (!fonts) return digits.length * 8 + 4;
  return measureText(digits, fonts.labelFont) + 4;
});
const contentWidth = computed(() => {
  const sum = indexWidth.value +
    columns.value.reduce((acc, _, c) => acc + (widths.value[c] ?? 64), 0) +
    ColumnGap * columns.value.length;
  return `calc(${sum}px + var(--table-gutter) + var(--panel-padding-inline))`;
});
const gridColumns = computed(() =>
  [`${indexWidth.value}px`, ...columns.value.map((_, c) => `${widths.value[c] ?? 64}px`)].join(" "));

const tableTheme = computed(() => {
  // Re-read theme tokens whenever stylesheet or palette changes.
  void themeVersion.value;
  void client.state.styleFile;
  if (cachedTableTheme) return cachedTableTheme;
  if (!probeField.value || !probeReadonly.value || !probeIndex.value || !probeTokens.value) return null;
  cachedTableTheme = readTableTheme(
    { field: probeField.value, readonly: probeReadonly.value, index: probeIndex.value, tokens: probeTokens.value },
    ensureContext(probe.value),
  );
  return cachedTableTheme;
});

const columnLayout = computed(() => {
  const colWidths = columns.value.map((_, c) => widths.value[c] ?? 64);
  const gutterPx = tableTheme.value?.gutterPx ?? 34;
  const paddingInlinePx = tableTheme.value?.paddingInlinePx ?? 16;
  return computeColumnLayout(gutterPx, indexWidth.value, colWidths, ColumnGap, paddingInlinePx);
});

const anchorRow = computed(() => {
  const candidate = pendingAnchorRow.value ?? props.focused ?? props.tabStop;
  if (candidate == null || candidate < 0 || candidate >= total.value) return null;
  return candidate;
});
watch(() => props.focused, () => {
  pendingAnchorRow.value = null;
  if (anchorRowFocused.value) scheduleDraw();
});

const activeOverlay = computed(() => {
  const cell = editing.value ?? gestureCell.value ?? hovered.value;
  if (!cell) return null;
  const { row, col } = cell;
  if (!isEditableNonBool(row, col)) return null;
  const layout = columnLayout.value;
  if (col >= layout.colLefts.length) return null;
  const left = layout.colLefts[col];
  const width = layout.colRights[col] - left;
  return { row, col, column: columns.value[col], type: types.value[col], left, width };
});

const visibleOverriddenRows = computed(() => {
  if (!overrides.available || total.value <= 0) return [];
  const tableMap = overrides.tables.get(props.node);
  if (!tableMap || !tableMap.size) return [];
  const from = start.value;
  const to = Math.min(total.value - 1, start.value + count.value);
  const rows = [];
  for (const row of tableMap.keys()) {
    if (row >= from && row <= to) rows.push(row);
  }
  return rows;
});

// Cache font strings once instead of calling getComputedStyle per cell on every refresh/scroll frame.
let context = null;
let cachedFonts = null;

function ensureContext(element) {
  if (!context && element) context = element.ownerDocument.createElement("canvas").getContext("2d");
  return context;
}

function readFonts() {
  if (!probe.value || !probeLabel.value) return null;
  const ctx = ensureContext(probe.value);
  const view = probe.value.ownerDocument.defaultView;
  const fieldStyle = view.getComputedStyle(probe.value);
  const labelStyle = view.getComputedStyle(probeLabel.value);
  const fieldFont = `${fieldStyle.fontWeight} ${fieldStyle.fontSize} ${fieldStyle.fontFamily}`;
  const labelFont = `${labelStyle.fontWeight} ${labelStyle.fontSize} ${labelStyle.fontFamily}`;
  ctx.font = fieldFont;
  const maxCharWidth = Math.max(ctx.measureText("0").width, ctx.measureText("W").width);
  cachedFonts = { fieldFont, labelFont, maxCharWidth };
  return cachedFonts;
}

function measureText(text, font) {
  const ctx = ensureContext(probe.value ?? probeLabel.value);
  if (!ctx) return text.length * 8;
  if (ctx.font !== font) ctx.font = font;
  return Math.ceil(ctx.measureText(text).width);
}

function cellWidth(value, type, fonts, minWidth) {
  if (value == null) return 0;
  if (type === "bool") return Checkbox;
  if (Array.isArray(value)) {
    const items = value.map((item) => formatValue(item, "float"));
    const upper = items.reduce((sum, item) => sum + item.length * fonts.maxCharWidth + FieldChrome, 0) +
      VectorGap * (items.length - 1);
    if (upper <= minWidth) return 0;
    return items.reduce((sum, item) => sum + measureText(item, fonts.fieldFont) + FieldChrome, 0) +
      VectorGap * (items.length - 1);
  }
  const text = formatValue(value, type);
  const swatch = /^#[0-9a-f]{6}/i.test(text) ? Swatch : 0;
  if (text.length * fonts.maxCharWidth + FieldChrome + swatch <= minWidth) return 0;
  return measureText(text, fonts.fieldFont) + FieldChrome + swatch;
}

function baselineColumnWidth(type, kind, fonts) {
  if (type === "bool") return Checkbox + FieldChrome;
  if (kind === BinRgba8) return measureText("#00000000", fonts.fieldFont) + FieldChrome + Swatch;
  if (type === "float") return measureText("-0.0000000000", fonts.fieldFont) + FieldChrome;
  if (type === "int") return measureText("-000000", fonts.fieldFont) + FieldChrome;
  return 0;
}

function initialColumnWidths(fonts) {
  const current = widths.value;
  const colTypes = types.value;
  const kinds = colKinds.value;
  return columns.value.map((column, c) => {
    if (current[c] !== undefined) return current[c];
    const header = measureText(column.name, fonts.labelFont) + FieldChrome;
    const baseline = baselineColumnWidth(colTypes[c], kinds[c], fonts);
    return Math.min(MaxWidth, Math.max(header, baseline, MinWidth));
  });
}

function grow(rows) {
  const fonts = cachedFonts ?? readFonts();
  if (!fonts) return;
  const current = widths.value;
  const next = initialColumnWidths(fonts);
  if (context && context.font !== fonts.fieldFont) context.font = fonts.fieldFont;
  const colTypes = types.value;
  for (const row of rows) {
    for (let c = 0; c < row.length; ++c) {
      const w = cellWidth(row[c], colTypes[c], fonts, next[c]);
      if (w > next[c]) next[c] = Math.min(MaxWidth, w);
    }
  }
  if (next.some((width, c) => width !== current[c])) widths.value = next;
}

function growFromBinary(decoded) {
  const fonts = cachedFonts ?? readFonts();
  if (!fonts) return;
  const current = widths.value;
  const colTypes = types.value;
  const next = initialColumnWidths(fonts);
  if (context && context.font !== fonts.fieldFont) context.font = fonts.fieldFont;
  for (let i = 0; i < decoded.rowCount; ++i) {
    for (let c = 0; c < decoded.colTypes.length; ++c) {
      const value = readBinaryCell(decoded.cols[c], decoded.colTypes[c], i);
      const w = cellWidth(value, colTypes[c], fonts, next[c]);
      if (w > next[c]) next[c] = Math.min(MaxWidth, w);
    }
  }
  if (next.some((width, c) => width !== current[c])) widths.value = next;
}

function drawNow() {
  if (drawRaf) {
    cancelAnimationFrame(drawRaf);
    drawRaf = 0;
  }
  if (!alive || !canvasEl.value || !scroller) return;
  renderer ??= createTableCanvasRenderer(canvasEl.value);
  const theme = tableTheme.value;
  const layout = columnLayout.value;
  if (!theme || !layout) return;

  const scrollerH = lastScrollerHeight > 0 ? lastScrollerHeight : scroller.clientHeight;
  const scrollerW = lastScrollerWidth > 0 ? lastScrollerWidth : scroller.clientWidth;

  if (bodyOffsetTop < 0 && body.value) {
    lastScrollTop = scroller.scrollTop;
    lastScrollLeft = scroller.scrollLeft;
    bodyOffsetTop = body.value.getBoundingClientRect().top - scroller.getBoundingClientRect().top + lastScrollTop;
  }

  const { wrapHeight: effectiveWrapH, canvasOffsetY, firstRow, lastRow } = computeCanvasWindow(
    total.value,
    RowHeight,
    scrollerH,
    lastScrollTop,
    bodyOffsetTop,
    CanvasOverscan,
    CanvasQuant,
  );
  const fullMode = layout.totalWidth <= MaxFullCanvasWidth;
  const drawOffsetX = fullMode ? 0 : Math.max(0, Math.min(Math.max(0, layout.totalWidth - scrollerW), lastScrollLeft));
  const wrapEl = canvasWrapEl.value;
  if (wrapEl) {
    const nextW = fullMode ? "100%" : `${Math.ceil(Math.min(Math.max(1, layout.totalWidth - drawOffsetX), scrollerW + 64))}px`;
    if (lastWrapH !== effectiveWrapH) {
      lastWrapH = effectiveWrapH;
      wrapEl.style.height = `${effectiveWrapH}px`;
    }
    if (lastWrapW !== nextW) {
      lastWrapW = nextW;
      wrapEl.style.width = nextW;
    }
    if (lastWrapX !== drawOffsetX || lastWrapY !== canvasOffsetY) {
      lastWrapX = drawOffsetX;
      lastWrapY = canvasOffsetY;
      wrapEl.style.transform = (drawOffsetX || canvasOffsetY) ? `translate(${drawOffsetX}px, ${canvasOffsetY}px)` : "";
    }
  }
  const overlay = activeOverlay.value;
  const dpr = canvasEl.value.ownerDocument.defaultView?.devicePixelRatio || 1;

  renderer.draw({
    total: total.value,
    rowHeight: RowHeight,
    canvasOffsetY,
    drawOffsetX,
    visibleHeight: Math.max(1, effectiveWrapH),
    visibleWidth: Math.max(1, scrollerW),
    scrollLeft: lastScrollLeft,
    firstRow,
    lastRow,
    layout,
    columns: columns.value,
    colTypes: types.value,
    editableFlags: editableFlags.value,
    hasData: hasData.value,
    theme,
    dpr,
    hoverRow: hoverRow.value,
    focusedRow: anchorRowFocused.value && anchorRow.value !== null ? anchorRow.value : -1,
    activeOverlayCell: overlay ? { row: overlay.row, col: overlay.col } : null,
    error: error.value,
    previewRow: previewRow.value,
    readCell: cellValue,
    isPreview,
    isColorColumn,
    formatValue,
    hexColor,
  });
}

function scheduleDraw() {
  if (!alive || drawRaf) return;
  drawRaf = requestAnimationFrame(drawNow);
}

function uiTypeForBinary(kind) {
  switch (kind) {
  case BinF32:
  case BinF64:
    return "float";
  case BinI32:
  case BinU32:
  case BinI64:
    return "int";
  case BinBool:
    return "bool";
  case BinRgba8:
  case BinUtf8:
    return "string";
  default:
    return null;
  }
}

function decodeBinaryWindow(view) {
  if (!view || view.byteLength < 16) return null;
  const endOffset = view.byteOffset + view.byteLength;
  const totalRows = view.getUint32(0, true);
  const firstRow = view.getUint32(4, true);
  const rowCount = view.getUint32(8, true);
  const colCount = view.getUint32(12, true);
  if (view.byteLength < 16 + colCount) return null;
  const colTypes = new Uint8Array(view.buffer, view.byteOffset + 16, colCount);
  let cursor = view.byteOffset + ((16 + colCount + 7) & ~7);
  if (cursor > endOffset) return null;
  const aligned8 = (view.byteOffset & 7) === 0;
  const cols = new Array(colCount);
  for (let c = 0; c < colCount; ++c) {
    const kind = colTypes[c];
    switch (kind) {
    case BinNull:
      cols[c] = null;
      break;
    case BinF32: {
      const span = ((rowCount * 4) + 7) & ~7;
      if (cursor + span > endOffset) return null;
      cols[c] = aligned8 ? new Float32Array(view.buffer, cursor, rowCount) : new Float32Array(view.buffer.slice(cursor, cursor + rowCount * 4));
      cursor += span;
      break;
    }
    case BinF64: {
      const span = rowCount * 8;
      if (cursor + span > endOffset) return null;
      cols[c] = aligned8 ? new Float64Array(view.buffer, cursor, rowCount) : new Float64Array(view.buffer.slice(cursor, cursor + span));
      cursor += span;
      break;
    }
    case BinI32: {
      const span = ((rowCount * 4) + 7) & ~7;
      if (cursor + span > endOffset) return null;
      cols[c] = aligned8 ? new Int32Array(view.buffer, cursor, rowCount) : new Int32Array(view.buffer.slice(cursor, cursor + rowCount * 4));
      cursor += span;
      break;
    }
    case BinU32: {
      const span = ((rowCount * 4) + 7) & ~7;
      if (cursor + span > endOffset) return null;
      cols[c] = aligned8 ? new Uint32Array(view.buffer, cursor, rowCount) : new Uint32Array(view.buffer.slice(cursor, cursor + rowCount * 4));
      cursor += span;
      break;
    }
    case BinI64: {
      const span = rowCount * 8;
      if (cursor + span > endOffset) return null;
      cols[c] = aligned8 ? new BigInt64Array(view.buffer, cursor, rowCount) : new BigInt64Array(view.buffer.slice(cursor, cursor + span));
      cursor += span;
      break;
    }
    case BinBool: {
      const span = (rowCount + 7) & ~7;
      if (cursor + span > endOffset) return null;
      cols[c] = new Uint8Array(view.buffer, cursor, rowCount);
      cursor += span;
      break;
    }
    case BinRgba8: {
      const span = ((rowCount * 4) + 7) & ~7;
      if (cursor + span > endOffset) return null;
      cols[c] = new Uint8Array(view.buffer, cursor, rowCount * 4);
      cursor += span;
      break;
    }
    case BinUtf8: {
      const offsetsBytes = (rowCount + 1) * 4;
      if (cursor + offsetsBytes > endOffset) return null;
      const offsets = aligned8
        ? new Uint32Array(view.buffer, cursor, rowCount + 1)
        : new Uint32Array(view.buffer.slice(cursor, cursor + offsetsBytes));
      const bytesStart = cursor + offsetsBytes;
      const totalBytes = rowCount > 0 ? offsets[rowCount] : 0;
      const span = (offsetsBytes + totalBytes + 7) & ~7;
      if (cursor + span > endOffset) return null;
      cols[c] = { offsets, buffer: view.buffer, bytesStart };
      cursor += span;
      break;
    }
    default:
      cols[c] = null;
      break;
    }
  }
  return { totalRows, firstRow, rowCount, colTypes, cols };
}

function applyPendingBinary() {
  binaryRaf = 0;
  const view = pendingBinary;
  pendingBinary = null;
  if (!view || !alive) return;
  const decoded = decodeBinaryWindow(view);
  if (!decoded) return;
  latestBinary = decoded;

  const wasEmpty = total.value === 0;
  if (total.value !== decoded.totalRows) total.value = decoded.totalRows;
  if (wasEmpty && total.value > 0) void nextTick(() => { bodyOffsetTop = -1; });
  if (colKinds.value.length !== decoded.colTypes.length) colKinds.value = Array.from(decoded.colTypes);
  if (types.value.length !== decoded.colTypes.length) types.value = Array.from(decoded.colTypes, uiTypeForBinary);
  if (!hasData.value) hasData.value = true;
  if (widths.value.length < decoded.colTypes.length) growFromBinary(decoded);

  drawNow();
}

function findScroller(element) {
  for (let parent = element?.parentElement; parent; parent = parent.parentElement) {
    const { overflowY } = parent.ownerDocument.defaultView.getComputedStyle(parent);
    if (overflowY === "auto" || overflowY === "scroll") return parent;
  }
  return null;
}

// The rows of the view from where the body is in the panel.
function measure(knownHeight) {
  if (!body.value || !scroller) return;
  const scrollerHeight = knownHeight ?? scroller.clientHeight;
  if (bodyOffsetTop < 0) {
    lastScrollTop = scroller.scrollTop;
    lastScrollLeft = scroller.scrollLeft;
    bodyOffsetTop = body.value.getBoundingClientRect().top - scroller.getBoundingClientRect().top + lastScrollTop;
  }
  const top = bodyOffsetTop - lastScrollTop;
  const first = Math.max(0, Math.floor(-top / RowHeight));
  const neededVisible = Math.max(1, Math.ceil(scrollerHeight / RowHeight));
  start.value = Math.max(0, first - Overscan);
  const desiredCount = neededVisible + 2 * Overscan;
  if (count.value === 0 || count.value < neededVisible + Overscan || count.value > neededVisible + 3 * Overscan) {
    count.value = desiredCount;
  }
}

function configureStream() {
  if (!stream || !streamSupported) return;
  const first = start.value;
  const winCount = Math.max(count.value, 1);
  if (first === configuredStart && winCount === configuredCount) return;
  configuredStart = first;
  configuredCount = winCount;
  stream.configure({ first, count: winCount });
}

function startFallbackPolling() {
  streamSupported = false;
  if (stream) {
    stream.close();
    stream = null;
  }
  latestBinary = null;
  pendingBinary = null;
  if (!timer && alive) timer = setInterval(poll, PollMs);
  void requestLoad(true);
}

function openStream() {
  if (stream) {
    stream.close();
    stream = null;
  }
  clearInterval(timer);
  timer = null;
  streamSupported = true;
  latestBinary = null;
  pendingBinary = null;
  measure();
  configuredStart = start.value;
  configuredCount = Math.max(count.value, 1);
  const targetNode = props.node;
  stream = client.dataStream({
    node: targetNode,
    params: { first: configuredStart, count: configuredCount },
    hz: displayHz,
    onData: (view) => {
      if (!alive || props.node !== targetNode) return;
      pendingBinary = view;
      if (!binaryRaf) binaryRaf = requestAnimationFrame(applyPendingBinary);
    },
    onUnsupported: () => {
      if (!alive || props.node !== targetNode) return;
      startFallbackPolling();
    },
    onClosed: () => {
      if (!alive || props.node !== targetNode) return;
      startFallbackPolling();
    },
  });
}

function requestLoad(force = true, knownHeight, immediateDraw = false) {
  measure(knownHeight);
  if (immediateDraw) drawNow();
  else scheduleDraw();
  if (streamSupported) {
    configureStream();
    return;
  }
  if (!force && start.value === loadedStart && count.value === loadedCount) return;
  if (inFlight) {
    pendingLoad = true;
    return;
  }
  void load();
}

async function load() {
  measure();
  const request = ++latest;
  const reqStart = start.value;
  const reqCount = Math.max(count.value, 1);
  inFlight = true;
  pendingLoad = false;
  try {
    const window = await client.request("rows", { id: props.node, first: reqStart, count: reqCount });
    if (request !== latest) return;
    loadedStart = reqStart;
    loadedCount = count.value;
    const wasEmpty = total.value === 0;
    total.value = window.total;
    if (wasEmpty && total.value > 0) void nextTick(() => { bodyOffsetTop = -1; });
    if (window.types?.length) types.value = window.types;
    jsonRows = new Map(window.rows.map((row, index) => [reqStart + index, row]));
    hasData.value = true;
    grow(window.rows);
    scheduleDraw();
  } catch (failure) {
    if (request === latest) error.value = { message: failure.message };
  } finally {
    if (request === latest) {
      inFlight = false;
      if (pendingLoad && alive && !streamSupported) {
        pendingLoad = false;
        void requestLoad(true);
      }
    }
  }
}

async function commit(row, column, value) {
  try {
    await client.request("setCell", {
      id: props.node, row, column: columns.value[column].name, value,
      ...(editGesture ? { gesture: editGesture } : {}),
    });
    error.value = null;
  } catch (failure) {
    error.value = { row, column, message: failure.message };
  }
  if (!streamSupported) await load();
  else scheduleDraw();
}

watch(total, (rows) => emit("rows", rows), { immediate: true });
watch([widths, columns, types, hasData, previewRow, activeOverlay, error], () => scheduleDraw(), { flush: "post" });
watch([() => themeVersion.value, () => client.state.styleFile], () => {
  cachedFonts = null;
  cachedTableTheme = null;
  bodyOffsetTop = -1;
  void nextTick(scheduleDraw);
});

let animation = 0;
let pendingHeight;
function onScroll(knownHeight) {
  if (knownHeight !== undefined) pendingHeight = knownHeight;
  if (animation) return;
  animation = requestAnimationFrame(() => {
    animation = 0;
    const h = pendingHeight;
    pendingHeight = undefined;
    requestLoad(false, h, true);
  });
}

function onInspectorScroll() {
  const nextTop = scroller.scrollTop;
  const nextLeft = scroller.scrollLeft;
  if (lastScrollTop === nextTop && lastScrollLeft === nextLeft) return;
  lastScrollTop = nextTop;
  lastScrollLeft = nextLeft;
  if (!editing.value && !gestureCell.value) {
    if (hovered.value) hovered.value = null;
    if (hoverRow.value !== -1) hoverRow.value = -1;
  }
  onScroll();
}

function poll() {
  if (!streamSupported && !inFlight && body.value?.checkVisibility()) requestLoad(true);
}

watch(() => props.node, () => {
  ++latest;
  inFlight = false;
  pendingLoad = false;
  loadedStart = -1;
  loadedCount = -1;
  configuredStart = -1;
  configuredCount = -1;
  lastWrapX = 0;
  lastWrapY = 0;
  lastWrapH = -1;
  lastWrapW = "";
  bodyOffsetTop = -1;
  cachedFonts = null;
  latestBinary = null;
  pendingBinary = null;
  if (binaryRaf) {
    cancelAnimationFrame(binaryRaf);
    binaryRaf = 0;
  }
  if (drawRaf) {
    cancelAnimationFrame(drawRaf);
    drawRaf = 0;
  }
  jsonRows = new Map();
  hasData.value = false;
  colKinds.value = [];
  types.value = [];
  widths.value = [];
  total.value = 0;
  error.value = null;
  previewRow.value = null;
  hoverRow.value = -1;
  pendingAnchorRow.value = null;
  anchorRowFocused.value = false;
  hovered.value = null;
  editing.value = null;
  gestureCell.value = null;
  editGesture = null;
  openStream();
});
onMounted(() => {
  scroller = findScroller(frame.value);
  lastScrollerHeight = scroller?.clientHeight ?? -1;
  lastScrollerWidth = scroller?.clientWidth ?? -1;
  lastScrollTop = scroller?.scrollTop ?? 0;
  lastScrollLeft = scroller?.scrollLeft ?? 0;
  scroller?.addEventListener("scroll", onInspectorScroll, { passive: true });
  const Observer = body.value?.ownerDocument.defaultView.ResizeObserver;
  if (Observer && scroller) {
    resize = new Observer((entries) => {
      const rect = entries[0]?.contentRect;
      const nextHeight = Math.round(rect?.height ?? scroller.clientHeight);
      const nextWidth = Math.round(rect?.width ?? scroller.clientWidth);
      const widthChanged = nextWidth !== lastScrollerWidth;
      const heightChanged = nextHeight !== lastScrollerHeight;
      if (!widthChanged && !heightChanged) return;
      // ResizeObserver fires with clean layout; read scroll & offset here so rAF never forces a reflow.
      lastScrollTop = scroller.scrollTop;
      lastScrollLeft = scroller.scrollLeft;
      if ((widthChanged || bodyOffsetTop < 0) && body.value) {
        bodyOffsetTop = body.value.getBoundingClientRect().top - scroller.getBoundingClientRect().top + lastScrollTop;
      }
      lastScrollerWidth = nextWidth;
      lastScrollerHeight = nextHeight;
      onScroll(nextHeight);
    });
    resize.observe(scroller);
  }
  openStream();
  // Measure display refresh rate once via rAF and sync stream pacing to it.
  const win = body.value?.ownerDocument.defaultView ?? window;
  const gaps = [];
  let prev = 0;
  const sampleHz = (now) => {
    hzProbeRaf = 0;
    if (!alive) return;
    if (prev) gaps.push(now - prev);
    prev = now;
    if (gaps.length < 15) {
      hzProbeRaf = win.requestAnimationFrame(sampleHz);
      return;
    }
    gaps.sort((a, b) => a - b);
    const median = gaps[gaps.length >> 1];
    if (median > 0) {
      const measured = Math.min(120, Math.max(15, Math.round(1000 / median)));
      if (Math.abs(measured - displayHz) > displayHz * 0.05) {
        displayHz = measured;
        if (stream && streamSupported) stream.configure(undefined, displayHz);
      }
    }
  };
  hzProbeRaf = win.requestAnimationFrame(sampleHz);
});
onBeforeUnmount(() => {
  alive = false;
  ++latest;
  inFlight = false;
  pendingLoad = false;
  if (stream) {
    stream.close();
    stream = null;
  }
  clearInterval(timer);
  scroller?.removeEventListener("scroll", onInspectorScroll);
  resize?.disconnect();
  if (animation) cancelAnimationFrame(animation);
  if (binaryRaf) cancelAnimationFrame(binaryRaf);
  if (drawRaf) cancelAnimationFrame(drawRaf);
  if (hzProbeRaf) (body.value?.ownerDocument.defaultView ?? window).cancelAnimationFrame(hzProbeRaf);
  renderer = null;
});
</script>

<template>
  <section class="wgui-panel-section inspector-table">
    <div class="table-section-head">
      <h4>{{ t("section.table", { count: total }) }}</h4>
      <button
        v-if="canToggleLock"
        type="button"
        class="table-lock wgui-ghost-btn"
        :class="{ active: tableLocked }"
        :title="tableLocked ? 'Unlock table' : 'Lock table'"
        :aria-label="tableLocked ? 'Unlock table' : 'Lock table'"
        :aria-pressed="tableLocked"
        @click="toggleTableLock"
      ><Lock v-if="tableLocked" :size="13" aria-hidden="true" /><Unlock v-else :size="13" aria-hidden="true" /></button>
    </div>
    <input ref="probe" class="table-probe" type="text" tabindex="-1" aria-hidden="true" />
    <span ref="probeLabel" class="table-column table-probe" aria-hidden="true" />
    <input ref="probeField" class="table-theme-probe" type="text" tabindex="-1" aria-hidden="true" />
    <span ref="probeReadonly" class="table-cell-value readonly table-theme-probe" aria-hidden="true" />
    <span ref="probeIndex" class="table-index table-theme-probe" aria-hidden="true" />
    <span ref="probeTokens" class="table-probe-tokens table-theme-probe" aria-hidden="true" />
    <div class="table-head-frame" :style="{ width: contentWidth }">
      <div class="table-grid table-head" :style="{ gridTemplateColumns: gridColumns }">
        <span class="table-index">#</span>
        <span v-for="column in columns" :key="column.name" class="table-column" :title="column.type">{{ column.name }}</span>
      </div>
    </div>
    <div ref="frame" class="table-frame" :style="{ width: contentWidth }">
      <div
        ref="body"
        class="table-body"
        :style="{ height: `${total * RowHeight}px` }"
        @pointermove="onBodyPointerMove"
        @pointerleave="onBodyPointerLeave"
        @click="onBodyClick"
      >
        <div ref="canvasWrapEl" class="table-canvas-wrap">
          <canvas ref="canvasEl" class="table-canvas" />
        </div>
        <button
          v-for="row in visibleOverriddenRows"
          :key="`rev-${row}`"
          type="button"
          class="revert table-revert wgui-ghost-btn"
          data-focus-slot="revert"
          :title="revertTitle(row)"
          :aria-label="revertTitle(row)"
          :style="{ top: `${row * RowHeight + RowHeight / 2}px` }"
          @pointerenter="previewRow = row"
          @pointerleave="previewRow = previewRow === row ? null : previewRow"
          @focus="previewRow = row"
          @blur="previewRow = previewRow === row ? null : previewRow"
          @click="revert(row)"
        >
          ↺
        </button>
        <div
          v-if="anchorRow !== null"
          class="table-grid table-row table-row-anchor wgui-row"
          :data-table-row="anchorRow"
          :tabindex="tabStop === anchorRow ? 0 : -1"
          :style="{
            gridTemplateColumns: gridColumns,
            transform: `translateY(${anchorRow * RowHeight}px)`,
            height: `${RowHeight}px`,
          }"
          @focusin="onAnchorFocusIn"
          @focusout="onAnchorFocusOut"
        >
          <span class="table-index" />
          <div
            v-for="(column, c) in columns"
            :key="column.name"
            class="table-cell"
            :data-table-col="c"
          >
            <span v-if="!column.readable || !hasData" class="readonly" />
            <input
              v-else-if="cellEditable(column) && types[c] === 'bool'"
              type="checkbox"
              :checked="Boolean(cellValue(anchorRow, c))"
              :data-focus-slot="`col:${c}`"
              :title="column.type"
              @change="commit(anchorRow, c, $event.target.checked)"
            />
            <div v-else-if="cellEditable(column) && isColorColumn(c, anchorRow)" class="color" :title="column.type">
              <button
                type="button"
                class="swatch table-color-trigger"
                :data-focus-slot="`col:${c}:swatch`"
                aria-haspopup="dialog"
                @keydown="onCellButtonKeydown($event, anchorRow, c)"
                @click="activateCell(anchorRow, c, $event.currentTarget)"
              />
              <button
                type="button"
                class="table-cell-value"
                :data-focus-slot="`col:${c}`"
                @keydown="onCellButtonKeydown($event, anchorRow, c)"
                @click="activateCell(anchorRow, c, $event.currentTarget)"
              />
            </div>
            <button
              v-else-if="cellEditable(column) && types[c]"
              type="button"
              class="table-cell-value"
              :class="{ numeric: types[c] === 'float' || types[c] === 'int' }"
              :data-focus-slot="`col:${c}`"
              :title="column.type"
              @keydown="onCellButtonKeydown($event, anchorRow, c)"
              @click="activateCell(anchorRow, c, $event.currentTarget)"
            />
            <button
              v-else
              type="button"
              class="table-cell-value readonly"
              :data-focus-slot="`col:${c}`"
              :title="column.type"
            />
          </div>
        </div>
        <div
          v-if="activeOverlay"
          class="table-active-row"
          :data-table-row="activeOverlay.row"
          :style="{ transform: `translateY(${activeOverlay.row * RowHeight}px)`, height: `${RowHeight}px` }"
        >
          <div
            class="table-cell table-active-cell"
            :data-table-col="activeOverlay.col"
            :class="{
              invalid: error?.row === activeOverlay.row && error?.column === activeOverlay.col,
              'revert-preview': isPreview(activeOverlay.row, activeOverlay.col),
            }"
            :style="{
              transform: `translateX(${activeOverlay.left}px)`,
              width: `${activeOverlay.width}px`,
              height: `${RowHeight}px`,
            }"
            @pointerdown.capture="onCellPointerDown(activeOverlay.row, activeOverlay.col)"
            @focusin="onCellFocusIn($event, activeOverlay.row, activeOverlay.col)"
            @focusout="onCellFocusOut($event, activeOverlay.row, activeOverlay.col)"
            @keydown.capture="onCellEditorKeydown($event, activeOverlay.row, activeOverlay.col)"
            @keydown.esc="onCellEditorEscape($event, activeOverlay.row, activeOverlay.col)"
          >
            <ParamEditor
              :type="activeOverlay.type"
              :rules="EmptyRules"
              :value="cellValue(activeOverlay.row, activeOverlay.col)"
              commit-on-release
              :link-title="activeOverlay.column.type"
              @commit="commit(activeOverlay.row, activeOverlay.col, $event)"
              @invalid="error = { row: activeOverlay.row, column: activeOverlay.col, message: $event.message }"
              @gesture-start="startGesture(activeOverlay.row, activeOverlay.col)"
              @gesture-end="endGesture(activeOverlay.row, activeOverlay.col)"
            />
          </div>
        </div>
      </div>
    </div>
    <p v-if="error" class="error table-error">
      <template v-if="error.row !== undefined">{{ t("table.error", { row: error.row, column: columns[error.column]?.name, message: error.message }) }}</template>
      <template v-else>{{ error.message }}</template>
    </p>
  </section>
</template>
