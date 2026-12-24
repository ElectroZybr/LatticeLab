<script setup lang="ts">
import { Lock, Unlock } from "lucide-vue-next";
import { computed, nextTick, onBeforeUnmount, onMounted, ref, shallowRef, watch } from "vue";
import { BinaryColumn, type LatticeValue, type ParamRules } from "../../../packages/lattice-sdk/src/index.ts";
import { formatValue, hexColor } from "../../controls/format.js";
import { useLocale } from "../../locale.js";
import { themeVersion } from "../../theme.js";
import ParamEditor from "../param/ParamEditor.vue";
import { computeColumnLayout, readTableTheme } from "./geometry.ts";
import { useTableInteraction } from "./interaction.ts";
import { createTextMeasurer } from "./measure.ts";
import { createTableCanvasRenderer, type TableCanvasRenderer } from "./renderer.ts";
import { useTableStream } from "./stream.ts";
import type { TableColumn, TableDescriptor, TableOverrides, TableTheme } from "./types.ts";
import { useTableViewport } from "./viewport.ts";

const RowHeight = 30, CanvasOverscan = 2, ColumnGap = 3;
const EmptyRules: ParamRules = Object.freeze({});

const props = withDefaults(defineProps<{
  table: TableDescriptor; overrides?: TableOverrides;
  focused?: number | null; tabStop?: number | null; showHeader?: boolean;
}>(), { showHeader: true });

const emit = defineEmits<{ rows: [count: number] }>();
const { t } = useLocale("wgui", "controls");

const body = ref<HTMLElement | null>(null), frame = ref<HTMLElement | null>(null);
const canvasWrapEl = ref<HTMLElement | null>(null), canvasEl = ref<HTMLCanvasElement | null>(null);
const probe = ref<HTMLElement | null>(null), probeLabel = ref<HTMLElement | null>(null);
const probeField = ref<HTMLElement | null>(null), probeReadonly = ref<HTMLElement | null>(null);
const probeIndex = ref<HTMLElement | null>(null), probeTokens = ref<HTMLElement | null>(null);
const widths = shallowRef<number[]>([]), previewRow = ref<number | null>(null);

let alive = true, drawRaf = 0;
let renderer: TableCanvasRenderer | null = null;
let cachedTheme: TableTheme | null = null;

const tableDesc = computed<TableDescriptor>(() => props.table);
const tableId = computed(() => props.table.id);
const columns = computed<TableColumn[]>(() => tableDesc.value.columns ?? []);
const tableLocked = computed(() => Boolean(tableDesc.value.locked));
const canToggleLock = computed(() => tableDesc.value.setExport !== undefined);
const cellEditable = (column: TableColumn | undefined): boolean => Boolean(column?.editable && !tableLocked.value);
const editableFlags = computed(() => columns.value.map((col) => cellEditable(col)));
const measurer = createTextMeasurer(probe, probeLabel);

function scheduleDraw(): void {
  if (!alive || drawRaf) return;
  drawRaf = requestAnimationFrame(drawNow);
}

const viewport = useTableViewport({
  rowHeight: RowHeight, body, frame,
  onWindowChange: (h, immediate) => stream.requestLoad(false, h, immediate),
  onScrollClearHover: () => ui.clearScrollHover(),
  onHzMeasured: (hz) => stream.setHz(hz),
});

const stream = useTableStream({
  tableId, columns, tableDesc, overrides: () => props.overrides, body,
  measureRange: viewport.measureRange, invalidateOffset: viewport.invalidateOffset, getHz: viewport.getHz,
  growRows: (rows) => {
    const next = measurer.computeGrownWidths(columns.value, widths.value, stream.types.value, stream.colKinds.value, rows);
    if (next) widths.value = next;
  },
  growBinary: (decoded) => {
    const next = measurer.computeGrownBinaryWidths(columns.value, widths.value, stream.types.value, stream.colKinds.value, decoded);
    if (next) widths.value = next;
  },
  scheduleDraw, drawNow,
  onNodeReset: () => {
    viewport.resetWrap(); measurer.invalidate();
    if (drawRaf) { cancelAnimationFrame(drawRaf); drawRaf = 0; }
    widths.value = []; previewRow.value = null; ui.reset();
  },
});

const rowOverrides = (row: number) => (row >= 0 ? props.overrides?.tables.get(tableId.value)?.get(row) ?? null : null);
const isPreview = (row: number, col: number): boolean => {
  if (row < 0 || previewRow.value !== row) return false;
  const map = rowOverrides(row), name = columns.value[col]?.name;
  return Boolean(map && name && Object.hasOwn(map, name));
};
const cellValue = (row: number, col: number): LatticeValue | undefined => {
  if (row < 0) return undefined;
  const name = columns.value[col]?.name;
  return name && isPreview(row, col) ? rowOverrides(row)?.[name] : stream.readRawCell(row, col);
};
const isColorColumn = (c: number, row: number): boolean =>
  stream.colKinds.value[c] === BinaryColumn.Rgba8 || (stream.types.value[c] === "string" && Boolean(hexColor(cellValue(row, c))));

const indexWidth = computed(() => {
  const digits = String(Math.max(stream.total.value - 1, 0));
  const fonts = measurer.readFonts();
  return fonts ? measurer.measureText(digits, fonts.labelFont) + 4 : digits.length * 8 + 4;
});
const contentWidth = computed(() => {
  const sum = indexWidth.value + columns.value.reduce((acc, _, c) => acc + (widths.value[c] ?? 64), 0) + ColumnGap * columns.value.length;
  return `calc(${sum}px + var(--table-gutter) + var(--panel-padding-inline))`;
});
const gridColumns = computed(() => [`${indexWidth.value}px`, ...columns.value.map((_, c) => `${widths.value[c] ?? 64}px`)].join(" "));
const tableTheme = computed(() => {
  void themeVersion.value;
  return (cachedTheme ??= readTableTheme(
    { field: probeField.value, readonly: probeReadonly.value, index: probeIndex.value, tokens: probeTokens.value },
    measurer.ensureContext(probe.value),
  ));
});
const columnLayout = computed(() => computeColumnLayout(
  tableTheme.value?.gutterPx ?? 34, indexWidth.value, columns.value.map((_, c) => widths.value[c] ?? 64),
  ColumnGap, tableTheme.value?.paddingInlinePx ?? 16,
));

const cellTooltip = (row: number, col: number): string =>
  measurer.resolveCellTooltip(
    columns.value[col], stream.types.value[col], stream.hasData.value && stream.hasRowData(row) ? cellValue(row, col) : undefined,
    isColorColumn(col, row), (columnLayout.value.colRights[col] ?? 0) - (columnLayout.value.colLefts[col] ?? 0), tableTheme.value,
  );

const ui = useTableInteraction({
  tableId, body, columns, types: stream.types, total: stream.total, columnLayout, rowHeight: RowHeight,
  focused: () => props.focused, tabStop: () => props.tabStop, cellEditable, hasRowData: stream.hasRowData,
  cellValue, cellTooltip, isColorColumn, commit: stream.commit, scheduleDraw,
});

const visibleOverriddenRows = computed(() => {
  if (!props.overrides?.available || stream.total.value <= 0) return [];
  const tableMap = props.overrides.tables.get(tableId.value);
  if (!tableMap?.size) return [];
  const from = stream.start.value, to = Math.min(stream.total.value - 1, from + stream.count.value);
  return [...tableMap.keys()].filter((row) => row >= from && row <= to);
});

function revertTitle(row: number): string {
  const rowMap = rowOverrides(row);
  if (!rowMap) return "";
  const list = columns.value.flatMap((col, idx) =>
    Object.hasOwn(rowMap, col.name) ? [`${col.name}: ${formatValue(rowMap[col.name], stream.types.value[idx])}`] : []);
  return t("table.revert", { values: list.join(" · ") });
}

function drawNow(): void {
  if (drawRaf) { cancelAnimationFrame(drawRaf); drawRaf = 0; }
  if (!alive || !canvasEl.value) return;
  const theme = tableTheme.value, layout = columnLayout.value;
  if (!theme || !layout) return;
  const synced = viewport.syncCanvasWrap(canvasWrapEl.value, stream.total.value, layout, CanvasOverscan);
  if (!synced) return;
  renderer ??= createTableCanvasRenderer(canvasEl.value);
  const overlay = ui.activeOverlay.value;
  renderer.draw({
    total: stream.total.value, rowHeight: RowHeight, canvasOffsetY: synced.canvasOffsetY, drawOffsetX: synced.drawOffsetX,
    visibleHeight: Math.max(1, synced.wrapHeight), visibleWidth: Math.max(1, synced.scrollerW), scrollLeft: synced.scrollLeft,
    firstRow: synced.firstRow, lastRow: synced.lastRow, layout, columns: columns.value, colTypes: stream.types.value,
    editableFlags: editableFlags.value, hasData: stream.hasData.value, theme,
    dpr: canvasEl.value.ownerDocument.defaultView?.devicePixelRatio || 1, hoverRow: ui.hoverRow.value,
    focusedRow: ui.anchorRowFocused.value && ui.anchorRow.value !== null ? ui.anchorRow.value : -1,
    activeOverlayCell: overlay ? { row: overlay.row, col: overlay.col } : null,
    error: stream.error.value, previewRow: previewRow.value, readCell: cellValue, isPreview, isColorColumn, formatValue, hexColor,
  });
}

watch(tableLocked, (locked) => { if (locked) ui.editing.value = null; scheduleDraw(); });
watch(stream.total, (rows) => emit("rows", rows), { immediate: true });
watch([widths, columns, stream.types, stream.hasData, previewRow, ui.activeOverlay, stream.error], scheduleDraw, { flush: "post" });
watch(themeVersion, () => { measurer.invalidate(); cachedTheme = null; viewport.invalidateOffset(); void nextTick(scheduleDraw); });
onMounted(() => { viewport.mount(); stream.openStream(); });
onBeforeUnmount(() => { alive = false; if (drawRaf) cancelAnimationFrame(drawRaf); viewport.unmount(); stream.stop(); renderer = null; });
</script>

<template>
  <section class="wgui-panel-section wgui-table inspector-table">
    <div v-if="showHeader" class="table-section-head">
      <h4>{{ tableDesc.name ? `${tableDesc.name} (${stream.total.value})` : t("section.table", { count: stream.total.value }) }}</h4>
      <button v-if="canToggleLock" type="button" class="table-lock wgui-ghost-btn" :class="{ active: tableLocked }"
        :title="t(tableLocked ? 'table.unlock' : 'table.lock')" :aria-label="t(tableLocked ? 'table.unlock' : 'table.lock')"
        :aria-pressed="tableLocked" @click="stream.toggleLock">
        <Lock v-if="tableLocked" :size="13" aria-hidden="true" /><Unlock v-else :size="13" aria-hidden="true" />
      </button>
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
        <span v-for="(column, c) in columns" :key="column.name" class="table-column" :title="measurer.resolveHeaderTooltip(column, widths[c] ?? 64)">{{ column.name }}</span>
      </div>
    </div>
    <div ref="frame" class="table-frame" :style="{ width: contentWidth }">
      <div ref="body" class="table-body" :style="{ height: `${stream.total.value * RowHeight}px` }"
        @pointermove="ui.onBodyPointerMove" @pointerleave="ui.onBodyPointerLeave" @click="ui.onBodyClick">
        <div ref="canvasWrapEl" class="table-canvas-wrap"><canvas ref="canvasEl" class="table-canvas" /></div>
        <button v-for="row in visibleOverriddenRows" :key="`rev-${row}`" type="button" class="revert table-revert wgui-ghost-btn"
          data-focus-slot="revert" :title="revertTitle(row)" :aria-label="revertTitle(row)" :style="{ top: `${row * RowHeight + RowHeight / 2}px` }"
          @pointerenter="previewRow = row" @pointerleave="previewRow = previewRow === row ? null : previewRow"
          @focus="previewRow = row" @blur="previewRow = previewRow === row ? null : previewRow"
          @click="previewRow = null; void stream.revert(row)">↺</button>
        <div v-if="ui.anchorRow.value !== null" class="table-grid table-row table-row-anchor wgui-row" :data-table-row="ui.anchorRow.value"
          :tabindex="tabStop === ui.anchorRow.value ? 0 : -1"
          :style="{ gridTemplateColumns: gridColumns, transform: `translateY(${ui.anchorRow.value * RowHeight}px)`, height: `${RowHeight}px` }"
          @focusin="ui.onAnchorFocusIn" @focusout="ui.onAnchorFocusOut">
          <span class="table-index" />
          <div v-for="(column, c) in columns" :key="column.name" class="table-cell" :data-table-col="c">
            <span v-if="!column.readable || !stream.hasData.value" class="readonly" />
            <input v-else-if="cellEditable(column) && stream.types.value[c] === 'bool'" type="checkbox"
              :checked="Boolean(cellValue(ui.anchorRow.value, c))" :data-focus-slot="`col:${c}`" :title="column.type"
              @change="stream.commit(ui.anchorRow.value, c, ($event.target as HTMLInputElement).checked, ui.getEditGesture())" />
            <div v-else-if="cellEditable(column) && isColorColumn(c, ui.anchorRow.value)" class="color" :title="column.type">
              <button type="button" class="swatch table-color-trigger" :data-focus-slot="`col:${c}:swatch`" aria-haspopup="dialog"
                @keydown="ui.onCellButtonKeydown($event, ui.anchorRow.value, c)" @click="ui.activateCell(ui.anchorRow.value, c, $event.currentTarget as HTMLElement)" />
              <button type="button" class="table-cell-value" :data-focus-slot="`col:${c}`"
                @keydown="ui.onCellButtonKeydown($event, ui.anchorRow.value, c)" @click="ui.activateCell(ui.anchorRow.value, c, $event.currentTarget as HTMLElement)" />
            </div>
            <button v-else-if="cellEditable(column) && stream.types.value[c]" type="button" class="table-cell-value"
              :class="{ numeric: stream.types.value[c] === 'float' || stream.types.value[c] === 'int' }" :data-focus-slot="`col:${c}`" :title="column.type"
              @keydown="ui.onCellButtonKeydown($event, ui.anchorRow.value, c)" @click="ui.activateCell(ui.anchorRow.value, c, $event.currentTarget as HTMLElement)" />
            <button v-else type="button" class="table-cell-value readonly" :data-focus-slot="`col:${c}`" :title="column.type" />
          </div>
        </div>
        <div v-if="ui.activeOverlay.value" class="table-active-row" :data-table-row="ui.activeOverlay.value.row"
          :style="{ transform: `translateY(${ui.activeOverlay.value.row * RowHeight}px)`, height: `${RowHeight}px` }">
          <div class="table-cell table-active-cell" :data-table-col="ui.activeOverlay.value.col"
            :class="{ invalid: stream.error.value?.row === ui.activeOverlay.value.row && stream.error.value?.column === ui.activeOverlay.value.col, 'revert-preview': isPreview(ui.activeOverlay.value.row, ui.activeOverlay.value.col) }"
            :style="{ transform: `translateX(${ui.activeOverlay.value.left}px)`, width: `${ui.activeOverlay.value.width}px`, height: `${RowHeight}px` }"
            @pointerdown.capture="ui.onCellPointerDown(ui.activeOverlay.value.row, ui.activeOverlay.value.col)"
            @focusin="ui.onCellFocusIn($event, ui.activeOverlay.value.row, ui.activeOverlay.value.col)"
            @focusout="ui.onCellFocusOut($event, ui.activeOverlay.value.row, ui.activeOverlay.value.col)"
            @keydown.capture="ui.onCellEditorKeydown($event, ui.activeOverlay.value.row, ui.activeOverlay.value.col)"
            @keydown.esc="ui.onCellEditorEscape($event, ui.activeOverlay.value.row, ui.activeOverlay.value.col)">
            <ParamEditor :type="ui.activeOverlay.value.type" :rules="EmptyRules" :value="cellValue(ui.activeOverlay.value.row, ui.activeOverlay.value.col)"
              commit-on-release :link-title="cellTooltip(ui.activeOverlay.value.row, ui.activeOverlay.value.col)"
              @commit="stream.commit(ui.activeOverlay.value.row, ui.activeOverlay.value.col, $event, ui.getEditGesture())"
              @invalid="stream.error.value = { row: ui.activeOverlay.value.row, column: ui.activeOverlay.value.col, message: $event.message }"
              @gesture-start="ui.startGesture(ui.activeOverlay.value.row, ui.activeOverlay.value.col)"
              @gesture-end="ui.endGesture(ui.activeOverlay.value.row, ui.activeOverlay.value.col)" />
          </div>
        </div>
      </div>
    </div>
    <p v-if="stream.error.value" class="error table-error">
      <template v-if="stream.error.value.row !== undefined">{{ t("table.error", { row: stream.error.value.row, column: columns[stream.error.value.column ?? 0]?.name, message: stream.error.value.message }) }}</template>
      <template v-else>{{ stream.error.value.message }}</template>
    </p>
  </section>
</template>
