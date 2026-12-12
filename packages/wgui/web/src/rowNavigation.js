import { computed, onBeforeUnmount, ref, watch } from "vue";
import { usePanelFocus } from "./panelFocus.js";
import { isFieldEditing } from "./fieldEditing.js";

const TextFieldSelector = 'input[type="text"], input[type="number"], input:not([type])';
const RowControlSelector = 'button:not(:disabled), input:not(:disabled):not([type="hidden"]), select:not(:disabled), a[href]';

function isVisibleControl(el) {
  return Boolean(el && el.isConnected && el.offsetParent !== null && !el.disabled);
}

function selectEditableText(el) {
  if (el?.matches?.(TextFieldSelector) && !el.readOnly) el.select?.();
}

export function rowControlsOf(row) {
  if (!row) return [];
  return [...row.querySelectorAll(RowControlSelector)].filter(
    (el) => isVisibleControl(el) && el.getAttribute?.("tabindex") !== "-1",
  );
}

export function slotOfControl(row, target) {
  if (!row || !target || target === row) return { kind: "row" };
  if (target.dataset?.focusSlot) return { kind: "slot", name: target.dataset.focusSlot };
  if (target.matches?.('input[type="range"]')) return { kind: "range" };
  if (target.matches?.('input[type="checkbox"]')) return { kind: "checkbox" };
  if (target.matches?.(".wgui-select, select")) return { kind: "select" };
  if (target.matches?.(TextFieldSelector)) {
    const inputs = rowControlsOf(row).filter((el) => el.matches?.(TextFieldSelector));
    return { kind: "text", index: Math.max(0, inputs.indexOf(target)) };
  }
  const controls = rowControlsOf(row);
  const index = controls.indexOf(target);
  return index >= 0 ? { kind: "index", index } : { kind: "row" };
}

export function findControlForSlot(row, slot) {
  if (!row || !slot || slot.kind === "row") return null;
  const controls = rowControlsOf(row);
  if (!controls.length) return null;
  if (slot.kind === "slot") return controls.find((el) => el.dataset?.focusSlot === slot.name) ?? null;
  if (slot.kind === "range") return controls.find((el) => el.matches?.('input[type="range"]')) ?? null;
  if (slot.kind === "checkbox") return controls.find((el) => el.matches?.('input[type="checkbox"]')) ?? null;
  if (slot.kind === "select") return controls.find((el) => el.matches?.(".wgui-select, select")) ?? null;
  if (slot.kind === "text") {
    const list = controls.filter((el) => el.matches?.(TextFieldSelector));
    return list.length ? (list[Math.min(slot.index ?? 0, list.length - 1)] ?? null) : null;
  }
  if (slot.kind === "index") return controls[Math.min(slot.index ?? 0, controls.length - 1)] ?? null;
  return null;
}

function focusRowTarget(row, slot = null) {
  if (!row) return null;
  const matched = findControlForSlot(row, slot);
  const target = matched ?? row;
  target.focus({ preventScroll: true });
  selectEditableText(matched);
  row.scrollIntoView?.({ block: "nearest", inline: "nearest" });
  return target;
}

export function stepRowControl(row, target, direction) {
  if (!row || !target || (target.matches?.('input[type="range"]') && isFieldEditing(target))) return false;
  if (target.matches?.(TextFieldSelector) && !target.readOnly) {
    const start = target.selectionStart;
    const end = target.selectionEnd;
    if (direction === "left" && (start !== 0 || end !== 0)) return false;
    if (direction === "right" && (start !== target.value.length || end !== target.value.length)) return false;
  }
  const controls = rowControlsOf(row);
  if (!controls.length) return false;
  const index = controls.indexOf(target);
  if (index < 0) {
    if (direction !== "right") return false;
    controls[0].focus({ preventScroll: true });
    selectEditableText(controls[0]);
    return true;
  }
  if (direction === "left") {
    const prev = index > 0 ? controls[index - 1] : row;
    prev.focus({ preventScroll: true });
    selectEditableText(prev);
    return true;
  }
  if (direction === "right" && index + 1 < controls.length) {
    const next = controls[index + 1];
    next.focus({ preventScroll: true });
    selectEditableText(next);
    return true;
  }
  return false;
}

/**
 * @param {{
 *   container: any,
 *   rowSelector: string,
 *   ids: any,
 *   idOf: (row: any) => any,
 *   findRow?: (id: any) => any,
 *   revealRow?: (id: any) => any,
 *   selectedId?: any,
 *   horizontalControls?: boolean,
 *   onExitTop?: () => any,
 *   onRowKeydown?: (event: KeyboardEvent, ctx: any) => any,
 *   onFocusRow?: (id: any) => any,
 *   panelRoot?: any,
 *   onPanelSearch?: () => any,
 *   fallbackFocus?: () => any,
 * }} options
 */
export function useRowNavigation({
  container,
  rowSelector,
  ids,
  idOf,
  findRow,
  revealRow,
  selectedId,
  horizontalControls = true,
  onExitTop,
  onRowKeydown,
  onFocusRow,
  panelRoot,
  onPanelSearch,
  fallbackFocus,
}) {
  /** @type {import("vue").Ref<any>} */
  const focusedId = ref(null);
  let stickySlot = null;
  let lastControl = null;

  const resolveRow = (id) => {
    if (!container.value || id === undefined || id === null) return null;
    if (findRow) return findRow(id);
    for (const row of container.value.querySelectorAll(rowSelector)) {
      if (idOf(row) === id) return row;
    }
    return null;
  };

  const tabStop = computed(() => {
    const list = ids.value ?? [];
    if (focusedId.value !== null && focusedId.value !== undefined && list.includes(focusedId.value)) return focusedId.value;
    const selected = selectedId?.value;
    if (selected !== null && selected !== undefined && list.includes(selected)) return selected;
    return list[0] ?? null;
  });

  // A virtual list renders a row only near the view or when it is focused: `revealRow(id)` resolves once the row
  // for the new focusedId is in the DOM, and the focus lands then.
  function focusRow(id, slot = null) {
    focusedId.value = id;
    const row = resolveRow(id);
    if (row || !revealRow) return focusRowTarget(row, slot);
    void Promise.resolve(revealRow(id)).then(() => {
      if (focusedId.value !== id) return;
      const landed = focusRowTarget(resolveRow(id), slot);
      if (landed && slot && slot.kind !== "row") stickySlot = { id, el: landed, slot };
    });
    return null;
  }

  function focusCurrent() {
    stickySlot = null;
    if (tabStop.value !== null && tabStop.value !== undefined) {
      const target = focusRow(tabStop.value);
      if (target) return true;
    }
    return Boolean(fallbackFocus?.());
  }

  if (panelRoot) {
    usePanelFocus(panelRoot, {
      focus: focusCurrent,
      ...(onPanelSearch ? { search: onPanelSearch } : {}),
    });
  }

  let observer = null;
  const stopObserver = watch(
    container,
    (el) => {
      observer?.disconnect();
      observer = null;
      if (!el) return;
      const Observer = el.ownerDocument?.defaultView?.MutationObserver ?? globalThis.MutationObserver;
      if (!Observer) return;
      observer = new Observer(() => {
        if (!lastControl) return;
        if (!lastControl.el.isConnected && lastControl.rowEl.isConnected) {
          const doc = el.ownerDocument;
          const active = doc?.activeElement;
          if (!active || active === doc.body || active === doc.documentElement) {
            lastControl.rowEl.focus({ preventScroll: true });
            stickySlot = { id: lastControl.rowId, el: lastControl.rowEl, slot: lastControl.slot };
          }
          lastControl = null;
        }
      });
      observer.observe(el, { childList: true, subtree: true });
    },
    { immediate: true, flush: "post" },
  );
  onBeforeUnmount(() => {
    stopObserver();
    observer?.disconnect();
    observer = null;
  });

  function onFocusIn(event) {
    const row = event.target?.closest?.(rowSelector);
    if (!row || !container.value?.contains(row)) {
      lastControl = null;
      return;
    }
    const id = idOf(row);
    focusedId.value = id;
    if (event.target === row) lastControl = null;
    else lastControl = { rowId: id, rowEl: row, el: event.target, slot: slotOfControl(row, event.target) };
  }

  function onPointerDown() {
    stickySlot = null;
  }

  function onKeydown(event) {
    if (event.altKey || event.ctrlKey || event.metaKey ||
        (event.key.startsWith("Arrow") && isFieldEditing(event.target))) return;
    const row = event.target?.closest?.(rowSelector);
    if (!row || !container.value?.contains(row)) return;
    const list = ids.value ?? [];
    if (!list.length) return;
    const id = idOf(row);
    const index = list.indexOf(id);
    if (index < 0) return;
    const onRow = event.target === row;

    if (onRowKeydown?.(event, { id, index, row, onRow, focusRow, ids: list })) return;

    if (horizontalControls && !onRow) {
      if (event.key === "Escape" && !event.defaultPrevented) {
        event.preventDefault();
        event.stopPropagation();
        stickySlot = null;
        row.focus({ preventScroll: true });
        return;
      }
      if (event.key === "ArrowLeft" || event.key === "ArrowRight") {
        if (stepRowControl(row, event.target, event.key === "ArrowLeft" ? "left" : "right")) {
          event.preventDefault();
          event.stopPropagation();
          stickySlot = null;
        }
        return;
      }
    } else if (horizontalControls && onRow && event.key === "ArrowRight") {
      if (stepRowControl(row, row, "right")) {
        event.preventDefault();
        event.stopPropagation();
        stickySlot = null;
      }
      return;
    }

    if ((event.key === "Home" || event.key === "End") && !onRow) return;

    let nextId;
    if (event.key === "ArrowDown") nextId = list[index + 1];
    else if (event.key === "ArrowUp") {
      if (index === 0) {
        event.preventDefault();
        event.stopPropagation();
        stickySlot = null;
        if (event.target.matches?.(TextFieldSelector)) event.target.blur();
        onExitTop?.();
        return;
      }
      nextId = list[index - 1];
    } else if (event.key === "Home") nextId = list[0];
    else if (event.key === "End") nextId = list.at(-1);
    else return;

    event.preventDefault();
    event.stopPropagation();
    if (nextId === undefined) return;
    if (event.key === "Home" || event.key === "End") {
      stickySlot = null;
      focusRow(nextId);
      onFocusRow?.(nextId);
      return;
    }
    const slot = stickySlot && stickySlot.id === id && stickySlot.el === event.target
      ? stickySlot.slot
      : slotOfControl(row, event.target);
    if (event.target.matches?.(TextFieldSelector)) event.target.blur();
    const landed = focusRow(nextId, slot);
    stickySlot = landed && slot.kind !== "row" ? { id: nextId, el: landed, slot } : null;
    onFocusRow?.(nextId);
  }

  return {
    focusedId,
    tabStop,
    focusRow,
    focusCurrent,
    resetSlot: () => {
      stickySlot = null;
    },
    onKeydown,
    onFocusIn,
    onPointerDown,
  };
}
