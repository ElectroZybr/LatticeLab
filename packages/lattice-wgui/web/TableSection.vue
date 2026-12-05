<script setup>
// The rows of a table node (Lattice::exportTable) as rows of the inspector: the panel scrolls them with the rest, only
// the rows near the view (and the focused one) are rendered and read, and the read window is refreshed while shown.
// A row is a row of the inspector's navigation; a cell is the editor of a param of its type.
import { computed, onBeforeUnmount, onMounted, ref, shallowRef, watch } from "vue";
import { client, formatValue, useLocale } from "wgui";
import { overrides, revertRow } from "./config.js";
import ParamEditor from "./controls/ParamEditor.vue";

const props = defineProps({ node: Number, table: Object, focused: Number, tabStop: Number });
const emit = defineEmits(["rows"]); // the row count, for the inspector's navigation
const { t } = useLocale("lattice-wgui", "inspector");

const RowHeight = 30; // a field and a gap: fields of neighbouring rows do not touch
const Overscan = 8;
const PollMs = 400;
const MaxWidth = 320; // px
const MinWidth = 32; // px, the narrowest column
// What a field adds to its text (padding 8px and border 1px on each side, with a margin), and the parts of composite
// editors: a color is a swatch beside its field, a vector a field per component.
const FieldChrome = 20;
const Swatch = 28 + 6;
const VectorGap = 4;
const Checkbox = 20;

const body = ref(null);
const frame = ref(null); // scrolls the rows sideways
const headFrame = ref(null); // the header, kept at the same sideways offset
const probe = ref(null); // a hidden field and a header label: the fonts the widths are measured in
const probeLabel = ref(null);
const total = ref(0);
const start = ref(0); // the first row near the view
const count = ref(0);
const cells = shallowRef(new Map()); // row → cells of the read window
const types = shallowRef([]);
const widths = shallowRef([]); // px per column, only grows while the node is shown
const error = ref(null);
const previewRow = ref(null);
const columns = computed(() => props.table?.columns ?? []);
let scroller = null;
let latest = 0;
let timer = null;
let resize = null;
let gestureSeq = 0;
let editGesture = null;

function startGesture() {
  if (!editGesture) editGesture = `g:table:${props.node}:${++gestureSeq}`;
}

function endGesture() {
  editGesture = null;
}

function rowOverrides(row) {
  return overrides.tables.get(props.node)?.get(row) ?? null;
}

function isPreview(row, column) {
  if (previewRow.value !== row) return false;
  const rowMap = rowOverrides(row);
  return Boolean(rowMap && Object.hasOwn(rowMap, columns.value[column]?.name));
}

function cellValue(row, column) {
  if (isPreview(row, column)) return rowOverrides(row)[columns.value[column].name];
  return cells.value.get(row)?.[column];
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
    await load();
  } catch (failure) {
    error.value = { row, column: 0, message: failure.message };
  }
}

const ColumnGap = 3; // px, as in the stylesheet
const indexWidth = computed(() => textPixels(String(Math.max(total.value - 1, 0)), probeLabel.value) + 4);
// Every column at the width its values need: narrower is neither readable nor editable, so a narrow panel scrolls the
// table sideways instead. The header and the rows take the same tracks and the same width.
const contentWidth = computed(() => {
  const sum = indexWidth.value +
    columns.value.reduce((total, _, c) => total + (widths.value[c] ?? 64), 0) +
    ColumnGap * columns.value.length;
  return `calc(${sum}px + var(--table-gutter) + var(--panel-padding-inline))`;
});
const gridColumns = computed(() =>
  [`${indexWidth.value}px`, ...columns.value.map((_, c) => `${widths.value[c] ?? 64}px`)].join(" "));
const rendered = computed(() => {
  const end = Math.min(total.value, start.value + count.value);
  const rows = [];
  for (let row = start.value; row < end; ++row) rows.push(row);
  if (props.focused != null && props.focused < total.value && (props.focused < start.value || props.focused >= end))
    rows.push(props.focused);
  return rows;
});

// Text widths in the fonts the table shows them in: a field's and a header label's.
let context = null;
function textPixels(text, element) {
  if (!element) return text.length * 8;
  context ??= element.ownerDocument.createElement("canvas").getContext("2d");
  const style = element.ownerDocument.defaultView.getComputedStyle(element);
  context.font = `${style.fontWeight} ${style.fontSize} ${style.fontFamily}`;
  return Math.ceil(context.measureText(text).width);
}

// The width the editor of a value needs: its text in a field, a color with its swatch, a vector per component.
function cellWidth(value, type) {
  if (value == null) return 0;
  if (type === "bool") return Checkbox;
  if (Array.isArray(value))
    return value.reduce((sum, item) => sum + textPixels(formatValue(item, "float"), probe.value) + FieldChrome, 0) +
      VectorGap * (value.length - 1);
  const text = formatValue(value, type);
  const width = textPixels(text, probe.value) + FieldChrome;
  return /^#[0-9a-f]{6}/i.test(text) ? width + Swatch : width;
}

function grow(rows) {
  const next = columns.value.map((column, c) =>
    Math.max(widths.value[c] ?? 0, textPixels(column.name, probeLabel.value) + FieldChrome, MinWidth));
  for (const row of rows)
    row.forEach((value, c) => { next[c] = Math.max(next[c], Math.min(MaxWidth, cellWidth(value, types.value[c]))); });
  if (next.some((width, c) => width !== widths.value[c])) widths.value = next;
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
  count.value = Math.ceil(scroller.clientHeight / RowHeight) + 2 * Overscan;
}

async function load() {
  measure();
  const request = ++latest;
  try {
    const window = await client.request("rows", { id: props.node, first: start.value, count: Math.max(count.value, 1) });
    if (request !== latest) return;
    total.value = window.total;
    if (window.types?.length) types.value = window.types;
    cells.value = new Map(window.rows.map((row, index) => [start.value + index, row]));
    grow(window.rows);
  } catch (failure) {
    if (request === latest) error.value = { message: failure.message };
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
  await load();
}

watch(total, (rows) => emit("rows", rows), { immediate: true });

// The header follows the rows sideways; a focused cell comes into view sideways (the panel brings its row).
function syncHead() {
  if (headFrame.value && frame.value) headFrame.value.scrollLeft = frame.value.scrollLeft;
}
function revealCell(event) {
  const view = frame.value;
  if (!view || event.target === view || event.target.classList.contains("table-row")) return;
  const box = view.getBoundingClientRect();
  const cell = event.target.getBoundingClientRect();
  const left = event.target.closest?.(".table-revert") ? box.left : box.left + indexWidth.value;
  if (cell.left < left) view.scrollLeft -= left - cell.left;
  else if (cell.right > box.right) view.scrollLeft += cell.right - box.right;
}

let animation = 0;
function onScroll() {
  if (animation) return;
  animation = requestAnimationFrame(() => {
    animation = 0;
    void load();
  });
}

function poll() {
  if (body.value?.checkVisibility()) void load();
}

watch(() => props.node, () => {
  cells.value = new Map();
  types.value = [];
  widths.value = [];
  error.value = null;
  previewRow.value = null;
  editGesture = null;
  void load();
});
onMounted(() => {
  scroller = findScroller(frame.value); // the panel: the frame scrolls only sideways
  scroller?.addEventListener("scroll", onScroll, { passive: true });
  const Observer = body.value?.ownerDocument.defaultView.ResizeObserver;
  if (Observer && scroller) {
    resize = new Observer(onScroll);
    resize.observe(scroller);
  }
  void load();
  timer = setInterval(poll, PollMs);
});
onBeforeUnmount(() => {
  ++latest;
  clearInterval(timer);
  scroller?.removeEventListener("scroll", onScroll);
  resize?.disconnect();
  if (animation) cancelAnimationFrame(animation);
});
</script>

<template>
  <section class="wgui-panel-section inspector-table">
    <h4>{{ t("section.table", { count: total }) }}</h4>
    <input ref="probe" class="table-probe" type="text" tabindex="-1" aria-hidden="true" />
    <span ref="probeLabel" class="table-column table-probe" aria-hidden="true" />
    <div ref="headFrame" class="table-head-frame">
      <div class="table-grid table-head" :style="{ gridTemplateColumns: gridColumns, width: contentWidth }">
        <span class="table-index">#</span>
        <span v-for="column in columns" :key="column.name" class="table-column" :title="column.type">{{ column.name }}</span>
      </div>
    </div>
    <div ref="frame" class="table-frame" @scroll="syncHead" @focusin="revealCell">
      <div ref="body" class="table-body" :style="{ height: `${total * RowHeight}px`, width: contentWidth }">
        <div v-for="row in rendered" :key="row" class="table-grid table-row wgui-row" :data-table-row="row"
          :tabindex="tabStop === row ? 0 : -1"
          :style="{ gridTemplateColumns: gridColumns, top: `${row * RowHeight}px`, height: `${RowHeight}px` }">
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
          <span class="table-index">{{ row }}</span>
          <div v-for="(column, c) in columns" :key="column.name" class="table-cell"
            :class="{ invalid: error?.row === row && error?.column === c, 'revert-preview': isPreview(row, c) }">
            <span v-if="!column.readable" class="readonly" :title="t('table.no_value', { type: column.type })">—</span>
            <span v-else-if="!cells.has(row)" class="readonly" />
            <ParamEditor v-else-if="column.editable && types[c]" :type="types[c]" :rules="{}"
              :value="cellValue(row, c)" commit-on-release :link-title="column.type"
              @commit="commit(row, c, $event)" @invalid="error = { row, column: c, message: $event.message }"
              @gesture-start="startGesture" @gesture-end="endGesture" />
            <span v-else class="readonly" :title="column.type">{{ formatValue(cellValue(row, c), types[c]) }}</span>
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
