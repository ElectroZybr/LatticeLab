import { computed, nextTick, ref, watch, type ComputedRef, type Ref, type ShallowRef } from "vue";
import type { ExportId, LatticeValue } from "../../../packages/lattice-sdk/src/index.ts";
import { hitTestCell } from "./geometry.ts";
import type { ActiveOverlay, CellCoord, ColumnLayout, TableColumn } from "./types.ts";

export interface TableInteractionOptions {
  tableId: ComputedRef<ExportId | null>;
  body: Ref<HTMLElement | null>;
  columns: ComputedRef<TableColumn[]>;
  types: ShallowRef<Array<string | null>>;
  total: Ref<number>;
  columnLayout: ComputedRef<ColumnLayout>;
  rowHeight: number;
  focused: () => number | null | undefined;
  tabStop: () => number | null | undefined;
  cellEditable: (column: TableColumn | undefined) => boolean;
  hasRowData: (row: number) => boolean;
  cellValue: (row: number, col: number) => LatticeValue | undefined;
  cellTooltip: (row: number, col: number) => string;
  isColorColumn: (col: number, row: number) => boolean;
  commit: (row: number, col: number, value: LatticeValue, gesture?: string | null) => Promise<void>;
  scheduleDraw: () => void;
}

const sameCell = (a: CellCoord | null, row: number, col: number): boolean => a !== null && a.row === row && a.col === col;
const cellFocusSlot = (col: number, control: Element): string => `col:${col}${control.matches("button.swatch") ? ":swatch" : ""}`;

export function useTableInteraction(opts: TableInteractionOptions) {
  const hoverRow = ref(-1);
  const hovered = ref<CellCoord | null>(null);
  const editing = ref<CellCoord | null>(null);
  const gestureCell = ref<CellCoord | null>(null);
  const pendingAnchorRow = ref<number | null>(null);
  const anchorRowFocused = ref(false);
  let gestureSeq = 0;
  let editGesture: string | null = null;

  const isEditableNonBool = (row: number, col: number): boolean =>
    row >= 0 && col >= 0 && row < opts.total.value &&
    Boolean(opts.cellEditable(opts.columns.value[col]) && opts.types.value[col] && opts.types.value[col] !== "bool" && opts.hasRowData(row));

  const anchorRow = computed<number | null>(() => {
    const candidate = pendingAnchorRow.value ?? opts.focused() ?? opts.tabStop();
    return candidate == null || candidate < 0 || candidate >= opts.total.value ? null : candidate;
  });

  watch(opts.focused, () => {
    pendingAnchorRow.value = null;
    if (anchorRowFocused.value) opts.scheduleDraw();
  });

  const activeOverlay = computed<ActiveOverlay | null>(() => {
    const cell = editing.value ?? gestureCell.value ?? hovered.value;
    if (!cell || !isEditableNonBool(cell.row, cell.col)) return null;
    const layout = opts.columnLayout.value;
    if (cell.col >= layout.colLefts.length) return null;
    const column = opts.columns.value[cell.col];
    const type = opts.types.value[cell.col];
    if (!column || !type) return null;
    const left = layout.colLefts[cell.col]!;
    return { row: cell.row, col: cell.col, column, type, left, width: layout.colRights[cell.col]! - left };
  });

  function focusAnchorCell(row: number, col: number): void {
    pendingAnchorRow.value = row;
    void nextTick(() => {
      const sel = col >= 0 ? `.table-row-anchor[data-table-row="${row}"] [data-focus-slot="col:${col}"]` : `.table-row-anchor[data-table-row="${row}"]`;
      opts.body.value?.querySelector<HTMLElement>(sel)?.focus({ preventScroll: true });
      pendingAnchorRow.value = null;
    });
  }

  function focusActiveControl(col: number, openPalette = false): void {
    void nextTick(() => {
      const cellEl = opts.body.value?.querySelector(`.table-active-cell[data-table-col="${col}"]`);
      const control = cellEl?.querySelector<HTMLElement>(openPalette ? "button.swatch" : 'input:not([type="hidden"]), button:not(.swatch)');
      if (!control) return;
      control.dataset.focusSlot = cellFocusSlot(col, control);
      control.focus({ preventScroll: true });
      if (openPalette) control.click();
      else (control as HTMLInputElement).select?.();
    });
  }

  function finishCell(row: number, col: number): void {
    const anchorEl = opts.body.value?.querySelector<HTMLElement>(`.table-row-anchor[data-table-row="${row}"]`);
    if (anchorEl) anchorEl.focus({ preventScroll: true });
    else (opts.body.value?.ownerDocument.activeElement as HTMLElement | null)?.blur?.();
    editing.value = null;
    if (sameCell(hovered.value, row, col)) hovered.value = null;
    focusAnchorCell(row, col);
  }

  function startGesture(row: number, col: number): void {
    if (!editGesture) editGesture = `g:table:${opts.tableId.value ?? 0}:${++gestureSeq}`;
    gestureCell.value = { row, col };
  }

  function endGesture(row: number, col: number): void {
    editGesture = null;
    if (!sameCell(gestureCell.value, row, col)) return;
    gestureCell.value = null;
    const doc = opts.body.value?.ownerDocument;
    const active = doc?.activeElement;
    const cellEl = opts.body.value?.querySelector(`[data-table-row="${row}"] [data-table-col="${col}"]`);
    if (!sameCell(editing.value, row, col) || (active && cellEl?.contains(active))) return;
    if (cellEl && active === doc?.body) finishCell(row, col);
    else editing.value = null;
  }

  function clearBodyHoverState(): void {
    if (hoverRow.value !== -1) { hoverRow.value = -1; opts.scheduleDraw(); }
    if (hovered.value) hovered.value = null;
    if (opts.body.value) {
      opts.body.value.style.cursor = "";
      opts.body.value.removeAttribute("title");
    }
  }

  function onBodyPointerMove(event: PointerEvent): void {
    if (gestureCell.value) return;
    const target = event.target as HTMLElement | null;
    if (target?.closest?.(".table-active-cell")) return;
    if (target?.closest?.(".table-revert")) {
      if (hovered.value) hovered.value = null;
      if (hoverRow.value !== -1) { hoverRow.value = -1; opts.scheduleDraw(); }
      return;
    }
    if (target !== opts.body.value || !opts.body.value) return;
    const hit = hitTestCell(event.offsetX, event.offsetY, opts.columnLayout.value, opts.rowHeight, opts.total.value);
    if (!hit) { clearBodyHoverState(); return; }
    if (hoverRow.value !== hit.row) { hoverRow.value = hit.row; opts.scheduleDraw(); }
    if (hit.col < 0) {
      if (hovered.value) hovered.value = null;
      opts.body.value.style.cursor = "";
      opts.body.value.removeAttribute("title");
      return;
    }
    const column = opts.columns.value[hit.col];
    const colType = opts.types.value[hit.col];
    const title = opts.cellTooltip(hit.row, hit.col);
    if (title) {
      if (opts.body.value.title !== title) opts.body.value.title = title;
    } else if (opts.body.value.hasAttribute("title")) {
      opts.body.value.removeAttribute("title");
    }
    if (isEditableNonBool(hit.row, hit.col)) {
      opts.body.value.style.cursor = (colType === "float" || colType === "int") ? "ew-resize" : opts.isColorColumn(hit.col, hit.row) ? "pointer" : "text";
      if (!sameCell(hovered.value, hit.row, hit.col)) hovered.value = { row: hit.row, col: hit.col };
    } else {
      opts.body.value.style.cursor = (opts.cellEditable(column) && colType === "bool" && opts.hasRowData(hit.row)) ? "pointer" : "";
      if (hovered.value) hovered.value = null;
    }
  }

  function onBodyPointerLeave(event: PointerEvent): void {
    if (gestureCell.value) return;
    if (event.relatedTarget && opts.body.value?.contains(event.relatedTarget as Node)) return;
    clearBodyHoverState();
  }

  function onBodyClick(event: MouseEvent): void {
    if (event.target !== opts.body.value) return;
    const hit = hitTestCell(event.offsetX, event.offsetY, opts.columnLayout.value, opts.rowHeight, opts.total.value);
    if (!hit || hit.col < 0) return;
    const { row, col } = hit;
    if (opts.cellEditable(opts.columns.value[col]) && opts.types.value[col] === "bool" && opts.hasRowData(row)) {
      void opts.commit(row, col, !Boolean(opts.cellValue(row, col)), editGesture);
      focusAnchorCell(row, col);
      return;
    }
    if (isEditableNonBool(row, col)) { editing.value = { row, col }; focusActiveControl(col, false); return; }
    focusAnchorCell(row, col);
  }

  function activateCell(row: number, col: number, triggerEl: HTMLElement | null): void {
    if (!isEditableNonBool(row, col) || !triggerEl) return;
    const openPalette = triggerEl.matches(".table-color-trigger");
    const rowEl = triggerEl.closest<HTMLElement>("[data-table-row]");
    if (rowEl && triggerEl.ownerDocument.activeElement === triggerEl) rowEl.focus({ preventScroll: true });
    editing.value = { row, col };
    focusActiveControl(col, openPalette);
  }

  function onCellButtonKeydown(event: KeyboardEvent, row: number, col: number): void {
    if (event.altKey || event.ctrlKey || event.metaKey || (event.key !== "Enter" && event.key !== " ")) return;
    event.preventDefault();
    event.stopPropagation();
    activateCell(row, col, event.currentTarget as HTMLElement | null);
  }

  function onCellPointerDown(row: number, col: number): void { if (isEditableNonBool(row, col)) editing.value = { row, col }; }
  function onCellFocusIn(event: FocusEvent, row: number, col: number): void {
    const target = event.target as HTMLElement | null;
    if (row < 0 || !target || target.matches('.table-cell-value, .table-color-trigger, input[type="checkbox"]')) return;
    target.dataset.focusSlot = cellFocusSlot(col, target);
    editing.value = { row, col };
  }
  function onCellFocusOut(event: FocusEvent, row: number, col: number): void {
    if ((event.currentTarget as HTMLElement | null)?.contains(event.relatedTarget as Node | null)) return;
    if (!sameCell(gestureCell.value, row, col) && sameCell(editing.value, row, col)) editing.value = null;
  }
  function onCellEditorKeydown(event: KeyboardEvent, row: number, col: number): void {
    if (event.key !== "Enter" || !(event.target as Element | null)?.matches('input[type="text"]') || !sameCell(editing.value, row, col)) return;
    event.preventDefault(); event.stopPropagation();
    finishCell(row, col);
  }
  function onCellEditorEscape(event: KeyboardEvent, row: number, col: number): void {
    if (!sameCell(editing.value, row, col)) return;
    event.preventDefault(); event.stopPropagation();
    editing.value = null;
    if (sameCell(hovered.value, row, col)) hovered.value = null;
    focusAnchorCell(row, col);
  }
  function onAnchorFocusIn(event: FocusEvent): void {
    if (hovered.value) hovered.value = null;
    const wholeRow = event.target === event.currentTarget;
    if (anchorRowFocused.value !== wholeRow) { anchorRowFocused.value = wholeRow; opts.scheduleDraw(); }
  }
  function onAnchorFocusOut(event: FocusEvent): void {
    if ((event.currentTarget as HTMLElement | null)?.contains(event.relatedTarget as Node | null)) return;
    if (anchorRowFocused.value) { anchorRowFocused.value = false; opts.scheduleDraw(); }
  }

  return {
    hoverRow, hovered, editing, gestureCell, anchorRow, anchorRowFocused, activeOverlay,
    startGesture, endGesture, onBodyPointerMove, onBodyPointerLeave, onBodyClick,
    onCellPointerDown, onCellFocusIn, onCellFocusOut, activateCell, onCellButtonKeydown,
    onCellEditorKeydown, onCellEditorEscape, onAnchorFocusIn, onAnchorFocusOut,
    getEditGesture: () => editGesture,
    clearScrollHover: () => { if (!editing.value && !gestureCell.value) { hovered.value = null; hoverRow.value = -1; } },
    reset: () => {
      hoverRow.value = -1; pendingAnchorRow.value = null; anchorRowFocused.value = false;
      hovered.value = null; editing.value = null; gestureCell.value = null; editGesture = null;
    },
  };
}
