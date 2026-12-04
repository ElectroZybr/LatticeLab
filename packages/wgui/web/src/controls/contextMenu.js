import { shallowRef } from "vue";
import { effectiveBind, formatShortcut, isMac } from "./keybinds.js";

const NonTextInputTypes = new Set([
  "button", "checkbox", "color", "file", "hidden", "image", "radio", "range", "reset", "submit",
]);

export const activeContextMenu = shallowRef(null);

export function normalizeMenuItems(items) {
  if (!Array.isArray(items)) return [];
  const result = [];
  for (const item of items) {
    if (!item) continue;
    if (item === "separator" || item.separator === true || item.type === "separator") {
      if (result.length && !result.at(-1).separator) result.push({ separator: true });
      continue;
    }
    if (typeof item.label !== "string" || !item.label) continue;
    result.push({
      id: item.id,
      label: item.label,
      action: item.action,
      disabled: Boolean(item.disabled),
      shortcut: item.shortcut,
      checked: item.checked,
      danger: Boolean(item.danger),
    });
  }
  if (result.at(-1)?.separator) result.pop();
  return result;
}

export function placeMenu(x, y, size, viewport, margin = 4) {
  let left = x;
  let top = y;
  if (left + size.width + margin > viewport.width) left = x - size.width;
  if (top + size.height + margin > viewport.height) top = y - size.height;
  const maxLeft = Math.max(margin, viewport.width - size.width - margin);
  const maxTop = Math.max(margin, viewport.height - size.height - margin);
  return {
    left: Math.max(margin, Math.min(left, maxLeft)),
    top: Math.max(margin, Math.min(top, maxTop)),
  };
}

export function nextMenuIndex(items, current, step) {
  const count = items?.length ?? 0;
  if (!count) return -1;
  const delta = step >= 0 ? 1 : -1;
  let index = current >= 0 && current < count ? current : delta > 0 ? -1 : count;
  for (let tried = 0; tried < count; ++tried) {
    index = (index + delta + count) % count;
    const item = items[index];
    if (item && !item.separator && !item.disabled) return index;
  }
  return -1;
}

export function boundaryMenuIndex(items, fromEnd = false) {
  if (!items?.length) return -1;
  const step = fromEnd ? -1 : 1;
  for (let index = fromEnd ? items.length - 1 : 0; index >= 0 && index < items.length; index += step) {
    const item = items[index];
    if (item && !item.separator && !item.disabled) return index;
  }
  return -1;
}

export function isTerminalElement(element) {
  return Boolean(element?.closest?.("[data-wgui-terminal]"));
}

export function isEditableElement(element) {
  if (!element) return null;
  const field = element.closest?.("textarea, input") ?? (element.tagName === "TEXTAREA" || element.tagName === "INPUT" ? element : null);
  if (field) {
    if (field.disabled) return null;
    if (field.tagName === "TEXTAREA") return field;
    const type = (field.type || "text").toLowerCase();
    return NonTextInputTypes.has(type) ? null : field;
  }
  if (element.isContentEditable) return element.closest?.("[contenteditable]") ?? element;
  const host = element.closest?.("[contenteditable='true'], [contenteditable=''], [contenteditable='plaintext-only']");
  return host && host.isContentEditable !== false ? host : null;
}

export function selectionState(target, editable, doc) {
  const hasRange = editable && Number.isFinite(editable.selectionStart) && Number.isFinite(editable.selectionEnd);
  let selectedText = "";
  let hasContent = false;
  if (hasRange) {
    const value = String(editable.value ?? "");
    selectedText = value.slice(editable.selectionStart, editable.selectionEnd);
    hasContent = value.length > 0;
  } else {
    selectedText = doc?.getSelection?.()?.toString() ?? "";
    hasContent = editable ? Boolean((editable.value ?? editable.textContent ?? "").length) : false;
  }
  return {
    editable,
    readOnly: Boolean(editable?.readOnly),
    selectedText,
    hasSelection: selectedText.length > 0,
    hasContent,
  };
}

function focusEditable(editable, doc) {
  if (editable && doc?.activeElement !== editable) editable.focus?.({ preventScroll: true });
}

function dispatchInput(editable, view) {
  const EventType = view?.Event ?? globalThis.Event;
  if (EventType) editable.dispatchEvent?.(new EventType("input", { bubbles: true }));
}

function insertText(editable, doc, view, text) {
  if (!text) return;
  if (typeof editable?.setRangeText === "function" && Number.isFinite(editable.selectionStart) && Number.isFinite(editable.selectionEnd)) {
    editable.setRangeText(text, editable.selectionStart, editable.selectionEnd, "end");
    dispatchInput(editable, view);
    return;
  }
  doc?.execCommand?.("insertText", false, text);
}

export function performCopy(editable, selectedText, doc, view) {
  focusEditable(editable, doc);
  if (view?.wguiEdit && (!editable || doc?.activeElement === editable)) {
    view.wguiEdit.copy();
    return;
  }
  if (selectedText && view?.navigator?.clipboard?.writeText) {
    void view.navigator.clipboard.writeText(selectedText).catch(() => {});
    return;
  }
  doc?.execCommand?.("copy");
}

export function performCut(editable, selectedText, doc, view) {
  focusEditable(editable, doc);
  if (view?.wguiEdit) {
    view.wguiEdit.cut();
    return;
  }
  if (selectedText && view?.navigator?.clipboard?.writeText) void view.navigator.clipboard.writeText(selectedText).catch(() => {});
  if (typeof editable?.setRangeText === "function" && Number.isFinite(editable.selectionStart) && Number.isFinite(editable.selectionEnd)) {
    editable.setRangeText("", editable.selectionStart, editable.selectionEnd, "end");
    dispatchInput(editable, view);
    return;
  }
  doc?.execCommand?.("cut");
}

export function performPaste(editable, doc, view) {
  focusEditable(editable, doc);
  if (view?.wguiEdit) {
    view.wguiEdit.paste();
    return;
  }
  if (view?.navigator?.clipboard?.readText) {
    void view.navigator.clipboard.readText().then((text) => insertText(editable, doc, view, text)).catch(() => {});
    return;
  }
  doc?.execCommand?.("paste");
}

export function performSelectAll(editable, doc) {
  focusEditable(editable, doc);
  if (typeof editable?.select === "function") {
    editable.select();
    return;
  }
  if (editable?.isContentEditable && doc?.createRange && doc?.getSelection) {
    const range = doc.createRange();
    range.selectNodeContents(editable);
    const selection = doc.getSelection();
    selection.removeAllRanges();
    selection.addRange(range);
  }
}

export function defaultContextMenuItems(event, t = (key) => key) {
  const target = event?.target ?? null;
  if (isTerminalElement(target)) return [];
  const doc = target?.ownerDocument ?? event?.view?.document ?? null;
  const view = doc?.defaultView ?? event?.view ?? null;
  const editable = isEditableElement(target);
  const state = selectionState(target, editable, doc);
  const mac = isMac(view);
  const shortcut = (verb) => formatShortcut(effectiveBind(verb), { mac }) || undefined;

  if (state.editable) {
    return [
      { id: "cut", label: t("context_menu.cut"), shortcut: shortcut("cut"), disabled: state.readOnly || !state.hasSelection, action: () => performCut(editable, state.selectedText, doc, view) },
      { id: "copy", label: t("context_menu.copy"), shortcut: shortcut("copy"), disabled: !state.hasSelection, action: () => performCopy(editable, state.selectedText, doc, view) },
      { id: "paste", label: t("context_menu.paste"), shortcut: shortcut("paste"), disabled: state.readOnly, action: () => performPaste(editable, doc, view) },
      "separator",
      { id: "selectAll", label: t("context_menu.select_all"), shortcut: shortcut("select_all"), disabled: !state.hasContent, action: () => performSelectAll(editable, doc) },
    ];
  }
  if (state.hasSelection) {
    return [
      { id: "copy", label: t("context_menu.copy"), shortcut: shortcut("copy"), disabled: false, action: () => performCopy(null, state.selectedText, doc, view) },
    ];
  }
  return [];
}

export function openContextMenu(source, items, options = {}) {
  const normalized = normalizeMenuItems(items);
  if (!normalized.length) {
    closeContextMenu("empty");
    return false;
  }
  source?.preventDefault?.();
  const x = source?.clientX ?? source?.x ?? 0;
  const y = source?.clientY ?? source?.y ?? 0;
  const target = source?.target ?? null;
  const view = target?.ownerDocument?.defaultView ?? source?.view ?? globalThis.window ?? null;
  activeContextMenu.value = {
    x,
    y,
    items: normalized,
    target,
    label: options.label ?? "",
    view,
    minWidth: options.minWidth ?? null,
    initialIndex: options.initialIndex ?? -1,
    anchor: options.anchor ?? null,
    onDismiss: options.onDismiss ?? null,
  };
  return true;
}

export function closeContextMenu(reason = "close") {
  const current = activeContextMenu.value;
  activeContextMenu.value = null;
  current?.onDismiss?.(reason);
}

export function isContextMenuOpen(view) {
  return Boolean(activeContextMenu.value && (!view || activeContextMenu.value.view === view));
}

export function watchContextMenu(target, t) {
  const onContextMenu = (event) => {
    if (event.defaultPrevented) return;
    if (event.target?.closest?.(".wgui-context-menu, .dv-context-menu")) {
      event.preventDefault();
      return;
    }
    const items = defaultContextMenuItems(event, t);
    if (items.length) openContextMenu(event, items, { label: t?.("context_menu.aria") ?? "context_menu.aria" });
    else closeContextMenu();
  };
  target.addEventListener("contextmenu", onContextMenu);
  return () => target.removeEventListener("contextmenu", onContextMenu);
}
