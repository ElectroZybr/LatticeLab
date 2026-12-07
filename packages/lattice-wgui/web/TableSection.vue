<script setup>
// The rows of a table node (Lattice::exportTable) as rows of the inspector: the panel scrolls them with the rest, only
// a fixed pool of rows near the view (plus an off-screen focused row) stays mounted, and live binary-capable tables
// stream their visible window at 60 Hz straight into existing DOM cells via typed arrays and `textContent`.
import { Lock, Unlock } from "lucide-vue-next";
import { computed, nextTick, onBeforeUnmount, onMounted, ref, shallowRef, watch } from "vue";
import { client, formatValue, hexColor, useLocale } from "wgui";
import { overrides, revertRow } from "./config.js";
import ParamEditor from "./controls/ParamEditor.vue";

const props = defineProps({ node: Number, table: Object, focused: Number, tabStop: Number });
const emit = defineEmits(["rows"]); // the row count, for the inspector's navigation
const { t } = useLocale("lattice-wgui", "inspector");

const RowHeight = 30; // a field and a gap: fields of neighbouring rows do not touch
const Overscan = 4;
const PoolStep = 16; // allocate pooled rows in chunks so vertical resizes rarely reshuffle `row % regular`
const PollMs = 400;
const MaxWidth = 320; // px
const MinWidth = 32; // px, the narrowest column
const FieldChrome = 20;
const Swatch = 28 + 6;
const VectorGap = 4;
const Checkbox = 20;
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
const probe = ref(null); // a hidden field and a header label: the fonts the widths are measured in
const probeLabel = ref(null);
const total = ref(0);
const start = ref(0); // the first row near the view
const count = ref(0);
const poolSize = ref(0); // fixed number of reusable DOM row slots
const hasData = ref(false);
const colKinds = shallowRef([]); // BinaryColumnType when known from binary stream
const types = shallowRef([]);
const widths = shallowRef([]); // px per column, only grows while the node is shown
const error = ref(null);
const previewRow = ref(null);
const hovered = ref(null); // { row, col }
const editing = ref(null); // { row, col }
const gestureCell = ref(null); // { row, col }
const columns = computed(() => props.table?.columns ?? []);
const tableLocked = computed(() => Boolean(props.table?.locked));
const canToggleLock = computed(() => props.table?.setExport !== undefined);
const cellEditable = (column) => Boolean(column?.editable && !tableLocked.value);
watch(tableLocked, (locked) => { if (locked) editing.value = null; });
async function toggleTableLock() {
  if (!canToggleLock.value) return;
  try {
    await client.request("setLock", { id: props.table.setExport, locked: !tableLocked.value });
  } catch (failure) {
    error.value = { message: failure?.message || String(failure) };
  }
}

const slotRowsRefs = []; // slotIndex -> HTMLElement
const slotCellsCache = []; // slotIndex -> { rowEl, colCount, cells: HTMLElement[] }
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
let latestBinary = null; // { firstRow, rowCount, colTypes, cols }
let jsonRows = new Map(); // row -> values[] (fallback for non-binary tables or edits)
let lastScrollerHeight = -1;
let lastScrollTop = 0;
let configuredStart = -1;
let configuredCount = -1;
let displayHz = 60;
let hzProbeRaf = 0;

function setSlotRef(slotIndex, el) {
  slotRowsRefs[slotIndex] = el;
  if (!el || slotCellsCache[slotIndex]?.rowEl !== el) slotCellsCache[slotIndex] = null;
}

function sameCell(a, row, col) {
  return a !== null && a.row === row && a.col === col;
}

function isEditorActive(row, col) {
  return row >= 0 && (sameCell(hovered.value, row, col) || sameCell(editing.value, row, col) || sameCell(gestureCell.value, row, col));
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
  if (cellEl && active === doc.body) finishCell(row, col, cellEl);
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

function onCellEnter(row, col) {
  if (row < 0) return;
  const column = columns.value[col];
  if (!cellEditable(column) || !types.value[col] || types.value[col] === "bool" || !hasRowData(row)) return;
  hovered.value = { row, col };
}

function onCellLeave(row, col) {
  if (sameCell(hovered.value, row, col)) hovered.value = null;
}

function onCellPointerDown(row, col) {
  if (row < 0) return;
  const column = columns.value[col];
  if (!cellEditable(column) || !types.value[col] || types.value[col] === "bool" || !hasRowData(row)) return;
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
  const openPalette = triggerEl.matches(".table-color-trigger");
  const rowEl = triggerEl?.closest?.("[data-table-row]");
  if (rowEl && triggerEl?.ownerDocument?.activeElement === triggerEl) rowEl.focus({ preventScroll: true });
  editing.value = { row, col };
  void nextTick(() => {
    const cellEl = body.value?.querySelector(`[data-table-row="${row}"] [data-table-col="${col}"]`);
    const control = cellEl?.querySelector(openPalette ? "button.swatch" : 'input:not([type="hidden"]), button:not(.swatch)');
    if (!control) return;
    control.dataset.focusSlot = cellFocusSlot(col, control);
    control.focus({ preventScroll: true });
    if (openPalette) control.click();
    else control.select?.();
  });
}

function onCellButtonKeydown(event, row, col) {
  if (event.altKey || event.ctrlKey || event.metaKey) return;
  if (event.key !== "Enter" && event.key !== " ") return;
  event.preventDefault();
  event.stopPropagation();
  activateCell(row, col, event.currentTarget);
}

function finishCell(row, col, cellEl) {
  const rowEl = cellEl.closest("[data-table-row]");
  if (!rowEl) return;
  // Moving focus commits the input via blur before its editor is replaced.
  rowEl.focus({ preventScroll: true });
  editing.value = null;
  if (sameCell(hovered.value, row, col)) hovered.value = null;
  void nextTick(() => {
    if (rowEl.dataset.tableRow !== String(row) || rowEl.ownerDocument.activeElement !== rowEl) return;
    cellEl.querySelector(".table-cell-value")?.focus({ preventScroll: true });
  });
}

function onCellEditorKeydown(event, row, col) {
  if (event.key !== "Enter" || !event.target?.matches?.('input[type="text"]')) return;
  if (!sameCell(editing.value, row, col)) return;
  event.preventDefault();
  event.stopPropagation();
  finishCell(row, col, event.currentTarget);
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
  } catch (failure) {
    error.value = { row, column: 0, message: failure.message };
  }
}

const ColumnGap = 3; // px, as in the stylesheet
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

// Fixed reusable pool indexed by `slotIndex`: existing visible rows stay anchored to their slot index `row % regularCount`
// so scrolling only repositions the recycled slot(s) instead of shifting or remounting DOM nodes.
const slotRows = computed(() => {
  const slots = Math.max(poolSize.value, 0);
  const result = new Array(slots).fill(-1);
  if (slots === 0 || total.value <= 0) return result;
  const regular = Math.max(1, slots - 1);
  const end = Math.min(total.value, start.value + count.value);
  const maxVisible = Math.min(end, start.value + regular);
  for (let row = start.value; row < maxVisible; ++row) {
    result[row % regular] = row;
  }
  if (slots > 1 && props.focused != null && props.focused >= 0 && props.focused < total.value &&
      (props.focused < start.value || props.focused >= maxVisible)) {
    result[regular] = props.focused;
  }
  return result;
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

function setNodeText(el, text) {
  const firstChild = el.firstChild;
  if (firstChild && firstChild.nodeType === 3 && !firstChild.nextSibling) {
    if (firstChild.nodeValue !== text) firstChild.nodeValue = text;
  } else if (el.textContent !== text) {
    el.textContent = text;
  }
}

function getSlotCells(slotIndex, rowEl, colCount) {
  const cached = slotCellsCache[slotIndex];
  if (cached && cached.rowEl === rowEl && cached.colCount === colCount) return cached.cells;
  const cells = new Array(colCount);
  const children = rowEl.children;
  for (let i = 0; i < children.length; ++i) {
    const child = children[i];
    const colAttr = child.dataset?.tableCol;
    if (colAttr !== undefined) cells[Number(colAttr)] = child;
  }
  slotCellsCache[slotIndex] = { rowEl, colCount, cells };
  return cells;
}

// Update idle DOM cells directly inside each pooled row element to avoid reactive Vue churn at 60 Hz.
function syncSlotDom(slotIndex) {
  const rowEl = slotRowsRefs[slotIndex];
  const row = slotRows.value[slotIndex];
  if (!rowEl || row == null || row < 0 || row >= total.value) return;
  const colTypes = types.value;
  const cols = columns.value;
  const cells = getSlotCells(slotIndex, rowEl, cols.length);

  for (let c = 0; c < cols.length; ++c) {
    if (!cols[c]?.readable || isEditorActive(row, c)) continue;
    const cellEl = cells[c];
    const first = cellEl?.firstElementChild;
    if (!first) continue;
    const val = cellValue(row, c);
    const colType = colTypes[c];
    if (first.type === "checkbox") {
      const checked = Boolean(val);
      if (first.checked !== checked) first.checked = checked;
    } else if (first.classList.contains("color")) {
      const swatch = first.firstElementChild;
      const btn = swatch?.nextElementSibling;
      const color = hexColor(val) ?? "";
      if (swatch && swatch.style.background !== color) swatch.style.background = color;
      if (swatch && swatch.title !== color) swatch.title = color;
      if (btn) setNodeText(btn, val ?? "");
    } else {
      setNodeText(first, val === undefined ? "" : formatValue(val, colType));
    }
  }
}

function syncAllSlots() {
  for (let i = 0; i < slotRowsRefs.length; ++i) syncSlotDom(i);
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

  let structural = false;
  if (total.value !== decoded.totalRows) {
    total.value = decoded.totalRows;
    structural = true;
  }
  if (colKinds.value.length !== decoded.colTypes.length) {
    colKinds.value = Array.from(decoded.colTypes);
    structural = true;
  }
  if (types.value.length !== decoded.colTypes.length) {
    types.value = Array.from(decoded.colTypes, uiTypeForBinary);
    structural = true;
  }
  if (!hasData.value) {
    hasData.value = true;
    structural = true;
  }

  if (widths.value.length < decoded.colTypes.length) {
    growFromBinary(decoded);
  }

  if (structural) {
    void nextTick(syncAllSlots);
  } else {
    syncAllSlots();
  }
}

function findScroller(element) {
  for (let parent = element?.parentElement; parent; parent = parent.parentElement) {
    const { overflowY } = parent.ownerDocument.defaultView.getComputedStyle(parent);
    if (overflowY === "auto" || overflowY === "scroll") return parent;
  }
  return null;
}

// The rows of the view from where the body is in the panel.
function measure() {
  if (!body.value || !scroller) return;
  const top = body.value.getBoundingClientRect().top - scroller.getBoundingClientRect().top;
  const first = Math.max(0, Math.floor(-top / RowHeight));
  start.value = Math.max(0, first - Overscan);
  const nextCount = Math.ceil(scroller.clientHeight / RowHeight) + 2 * Overscan;
  count.value = nextCount;
  const neededPool = Math.max(nextCount, 1) + 1;
  if (poolSize.value < neededPool) poolSize.value = Math.ceil(neededPool / PoolStep) * PoolStep;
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

function requestLoad(force = true) {
  measure();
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
    total.value = window.total;
    if (window.types?.length) types.value = window.types;
    jsonRows = new Map(window.rows.map((row, index) => [reqStart + index, row]));
    hasData.value = true;
    grow(window.rows);
    void nextTick(syncAllSlots);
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
}

watch(total, (rows) => emit("rows", rows), { immediate: true });
watch([slotRows, types, hasData, columns, previewRow, editing, hovered, gestureCell], syncAllSlots, { flush: "post" });

function revealCell(event) {
  if (!scroller || event.target.classList.contains("table-row")) return;
  const left = scroller.getBoundingClientRect().left + scroller.clientLeft;
  const cell = event.target.getBoundingClientRect();
  const right = left + scroller.clientWidth;
  if (cell.left < left) scroller.scrollLeft -= left - cell.left;
  else if (cell.right > right) scroller.scrollLeft += cell.right - right;
}

let animation = 0;
function onScroll() {
  if (animation) return;
  animation = requestAnimationFrame(() => {
    animation = 0;
    requestLoad(false);
  });
}

function onInspectorScroll() {
  if (lastScrollTop === scroller.scrollTop) return;
  lastScrollTop = scroller.scrollTop;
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
  cachedFonts = null;
  latestBinary = null;
  pendingBinary = null;
  if (binaryRaf) {
    cancelAnimationFrame(binaryRaf);
    binaryRaf = 0;
  }
  jsonRows = new Map();
  hasData.value = false;
  colKinds.value = [];
  types.value = [];
  widths.value = [];
  total.value = 0;
  error.value = null;
  previewRow.value = null;
  hovered.value = null;
  editing.value = null;
  gestureCell.value = null;
  editGesture = null;
  openStream();
});
watch(() => client.state.styleFile, () => {
  cachedFonts = null;
});
onMounted(() => {
  scroller = findScroller(frame.value);
  lastScrollerHeight = scroller?.clientHeight ?? -1;
  lastScrollTop = scroller?.scrollTop ?? 0;
  scroller?.addEventListener("scroll", onInspectorScroll, { passive: true });
  const Observer = body.value?.ownerDocument.defaultView.ResizeObserver;
  if (Observer && scroller) {
    resize = new Observer((entries) => {
      const nextHeight = Math.round(entries[0]?.contentRect.height ?? scroller.clientHeight);
      if (nextHeight === lastScrollerHeight) return;
      lastScrollerHeight = nextHeight;
      onScroll();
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
  if (hzProbeRaf) (body.value?.ownerDocument.defaultView ?? window).cancelAnimationFrame(hzProbeRaf);
  slotRowsRefs.length = 0;
  slotCellsCache.length = 0;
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
    <div class="table-head-frame" :style="{ width: contentWidth }">
      <div class="table-grid table-head" :style="{ gridTemplateColumns: gridColumns }">
        <span class="table-index">#</span>
        <span v-for="column in columns" :key="column.name" class="table-column" :title="column.type">{{ column.name }}</span>
      </div>
    </div>
    <div ref="frame" class="table-frame" :style="{ width: contentWidth }" @focusin="revealCell">
      <div ref="body" class="table-body" :style="{ height: `${total * RowHeight}px` }">
        <div
          v-for="(row, slotIndex) in slotRows"
          :key="slotIndex"
          :ref="(el) => setSlotRef(slotIndex, el)"
          v-show="row >= 0 && row < total"
          class="table-grid table-row wgui-row"
          :data-table-row="row >= 0 ? row : undefined"
          :tabindex="row >= 0 && tabStop === row ? 0 : -1"
          :style="{
            gridTemplateColumns: gridColumns,
            transform: `translate3d(0, ${Math.max(0, row) * RowHeight}px, 0)`,
            height: `${RowHeight}px`,
          }"
        >
          <button
            v-if="overrides.available && rowOverrides(row)"
            type="button"
            class="revert table-revert wgui-ghost-btn"
            data-focus-slot="revert"
            :title="revertTitle(row)"
            :aria-label="revertTitle(row)"
            @pointerenter="previewRow = row"
            @pointerleave="previewRow = previewRow === row ? null : previewRow"
            @focus="previewRow = row"
            @blur="previewRow = previewRow === row ? null : previewRow"
            @click="revert(row)"
          >
            ↺
          </button>
          <span class="table-index">{{ row >= 0 ? row : "" }}</span>
          <div
            v-for="(column, c) in columns"
            :key="column.name"
            class="table-cell"
            :data-table-col="c"
            :class="{ invalid: error?.row === row && error?.column === c, 'revert-preview': isPreview(row, c) }"
            @pointerenter="onCellEnter(row, c)"
            @pointerleave="onCellLeave(row, c)"
            @pointerdown.capture="onCellPointerDown(row, c)"
            @focusin="onCellFocusIn($event, row, c)"
            @focusout="onCellFocusOut($event, row, c)"
            @keydown.capture="onCellEditorKeydown($event, row, c)"
          >
            <span v-if="!column.readable" class="readonly" :title="t('table.no_value', { type: column.type })">—</span>
            <span v-else-if="!hasData" class="readonly" />
            <input
              v-else-if="cellEditable(column) && types[c] === 'bool'"
              type="checkbox"
              :data-focus-slot="`col:${c}`"
              :title="column.type"
              @change="commit(row, c, $event.target.checked)"
            />
            <ParamEditor
              v-else-if="cellEditable(column) && types[c] && isEditorActive(row, c)"
              :type="types[c]"
              :rules="EmptyRules"
              :value="cellValue(row, c)"
              commit-on-release
              :link-title="column.type"
              @commit="commit(row, c, $event)"
              @invalid="error = { row, column: c, message: $event.message }"
              @gesture-start="startGesture(row, c)"
              @gesture-end="endGesture(row, c)"
            />
            <div v-else-if="cellEditable(column) && isColorColumn(c, row)" class="color" :title="column.type">
              <button
                type="button"
                class="swatch table-color-trigger"
                :data-focus-slot="`col:${c}:swatch`"
                aria-haspopup="dialog"
                @keydown="onCellButtonKeydown($event, row, c)"
                @click="activateCell(row, c, $event.currentTarget)"
              />
              <button
                type="button"
                class="table-cell-value"
                :data-focus-slot="`col:${c}`"
                @keydown="onCellButtonKeydown($event, row, c)"
                @click="activateCell(row, c, $event.currentTarget)"
              />
            </div>
            <button
              v-else-if="cellEditable(column) && types[c]"
              type="button"
              class="table-cell-value"
              :class="{ numeric: types[c] === 'float' || types[c] === 'int' }"
              :data-focus-slot="`col:${c}`"
              :title="column.type"
              @keydown="onCellButtonKeydown($event, row, c)"
              @click="activateCell(row, c, $event.currentTarget)"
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
      </div>
    </div>
    <p v-if="error" class="error table-error">
      <template v-if="error.row !== undefined">{{ t("table.error", { row: error.row, column: columns[error.column]?.name, message: error.message }) }}</template>
      <template v-else>{{ error.message }}</template>
    </p>
  </section>
</template>
