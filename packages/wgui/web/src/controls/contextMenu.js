import { shallowRef, watch } from "vue";
import { effectiveBind, formatShortcut, isMac } from "./keybinds.js";

const NonTextInputTypes = new Set([
  "button", "checkbox", "color", "file", "hidden", "image", "radio", "range", "reset", "submit",
]);

const PreservedMenuFields = [
  "kind", "command", "export", "args", "enabledBy", "choices", "currentValue",
  "locale", "fallback", "labelArgs", "icon", "tone", "bind",
  "showBind", "run", "submenu", "passWindow", "add", "context",
];

const contextRegistry = new WeakMap();

const BuiltinContextMenus = Object.freeze({
  editable: [
    { id: "context:editable:cut", kind: "command", command: "cut", bind: "cut", label: "context_menu.cut", locale: "wgui.controls" },
    { id: "context:editable:copy", kind: "command", command: "copy", bind: "copy", label: "context_menu.copy", locale: "wgui.controls" },
    { id: "context:editable:paste", kind: "command", command: "paste", bind: "paste", label: "context_menu.paste", locale: "wgui.controls" },
    { id: "context:editable:sep-select", kind: "separator" },
    { id: "context:editable:select-all", kind: "command", command: "select_all", bind: "select_all", label: "context_menu.select_all", locale: "wgui.controls" },
  ],
  selection: [
    { id: "context:selection:copy", kind: "command", command: "copy", bind: "copy", label: "context_menu.copy", locale: "wgui.controls" },
  ],
  tab: [
    { id: "context:tab:popout", kind: "command", command: "popout", label: "panel.popout", locale: "wgui.shell" },
    { id: "context:tab:sep-close", kind: "separator" },
    { id: "context:tab:close", kind: "command", command: "close", label: "panel.close", locale: "wgui.shell" },
    { id: "context:tab:close-others", kind: "command", command: "close_others", label: "panel.close_others", locale: "wgui.shell" },
    { id: "context:tab:sep-style", kind: "separator" },
    { id: "context:tab:tabs-style", kind: "command", command: "tabs_style", label: "tabs.style", locale: "wgui.shell" },
    { id: "context:tab:tabs-edge", kind: "command", command: "tabs_edge", label: "tabs.edge", locale: "wgui.shell" },
  ],
});

export const activeContextMenu = shallowRef(null);

export function normalizeMenuItems(items) {
  if (!Array.isArray(items)) return [];
  const result = [];
  for (const item of items) {
    if (!item) continue;
    if (item === "separator" || item.separator === true || item.type === "separator" || item.kind === "separator") {
      if (result.length && !result.at(-1).separator) result.push({ separator: true });
      continue;
    }
    const rawChildren = Array.isArray(item.items) ? item.items : Array.isArray(item.children) ? item.children : null;
    if (item.kind === "group" || rawChildren) {
      if (typeof item.label !== "string" || !item.label) continue;
      const children = normalizeMenuItems(rawChildren ?? []);
      if (!children.length) continue;
      const entry = {
        id: item.id,
        kind: "group",
        label: item.label,
        submenu: item.submenu ?? true,
        disabled: Boolean(item.disabled),
        items: children,
      };
      for (const field of ["locale", "fallback", "labelArgs", "icon"]) {
        if (item[field] !== undefined) entry[field] = item[field];
      }
      result.push(entry);
      continue;
    }
    if (typeof item.label !== "string" || !item.label) continue;
    const normalized = {
      id: item.id,
      label: item.label,
      action: item.action,
      disabled: Boolean(item.disabled),
      shortcut: item.shortcut,
      checked: item.checked,
      danger: Boolean(item.danger || item.tone === "danger"),
    };
    for (const field of PreservedMenuFields) {
      if (item[field] !== undefined) normalized[field] = item[field];
    }
    result.push(normalized);
  }
  if (result.at(-1)?.separator) result.pop();
  return result;
}

export function normalizeLinkPath(text) {
  if (typeof text !== "string") return null;
  const trimmed = text.trim();
  if (trimmed.startsWith("&/")) return trimmed.length > 2 ? trimmed : null;
  if (trimmed.startsWith("/")) return trimmed.length > 1 ? `&${trimmed}` : null;
  return null;
}

/** @param {string} text @param {Window | null} [view] */
export async function writeClipboardText(text, view = globalThis.window) {
  const value = String(text ?? "");
  if (!value) return false;
  if (view?.wguiEdit?.writeText) {
    await view.wguiEdit.writeText(value);
    return true;
  }
  if (view?.navigator?.clipboard?.writeText) {
    await view.navigator.clipboard.writeText(value);
    return true;
  }
  return false;
}

/** @param {Window | null} [view] */
export async function readClipboardText(view = globalThis.window) {
  if (view?.wguiEdit?.readText) return await view.wguiEdit.readText();
  if (view?.navigator?.clipboard?.readText) return await view.navigator.clipboard.readText();
  throw new Error("Clipboard API unavailable");
}

export function registerContextMenu(element, scope, resolve) {
  if (!element || typeof scope !== "string" || !scope || typeof resolve !== "function") return () => {};
  const entry = { scope, resolve };
  let list = contextRegistry.get(element);
  if (!list) {
    list = [];
    contextRegistry.set(element, list);
  }
  list.push(entry);
  return () => {
    const current = contextRegistry.get(element);
    if (!current) return;
    const index = current.indexOf(entry);
    if (index >= 0) current.splice(index, 1);
    if (!current.length) contextRegistry.delete(element);
  };
}

export function useContextTarget(elRef, scope, resolve) {
  watch(
    elRef,
    (element, _, onCleanup) => {
      if (!element) return;
      onCleanup(registerContextMenu(element, scope, resolve));
    },
    { immediate: true, flush: "post" },
  );
}

function collectContextProviders(target, event = null) {
  const providers = [];
  for (let el = target; el; el = el.parentElement ?? null) {
    const entries = contextRegistry.get(el);
    if (!entries?.length) continue;
    for (const provider of entries) {
      const data = provider.resolve({ target, currentTarget: el, event });
      if (data) providers.push({ scope: provider.scope, element: el, data });
    }
  }
  return providers;
}

export function findContextCommand(target, commandNames) {
  const names = Array.isArray(commandNames) ? commandNames : [commandNames];
  for (const provider of collectContextProviders(target)) {
    const commands = provider.data?.commands;
    if (!commands) continue;
    for (const name of names) {
      const cmd = commands[name];
      if (cmd && !cmd.hidden && !cmd.disabled && typeof cmd.run === "function") {
        return { name, command: cmd, data: provider.data, scope: provider.scope };
      }
    }
  }
  return null;
}

export function resolveContextMenuEntries(entries, data = {}, contextVars = {}) {
  if (!Array.isArray(entries) || !entries.length) return [];
  const hasContext = Object.keys(contextVars).length > 0;
  const resolved = [];
  for (const entry of entries) {
    if (!entry) continue;
    if (entry === "separator" || entry.separator === true || entry.kind === "separator") {
      resolved.push("separator");
      continue;
    }
    if (entry.kind === "group") {
      const nested = resolveContextMenuEntries(entry.items, data, contextVars);
      if (nested.length) resolved.push({ ...entry, items: nested });
      continue;
    }
    if (entry.kind === "command") {
      const handler = data?.commands?.[entry.command];
      if (!handler || handler.hidden) continue;
      if (Array.isArray(handler.choices)) {
        resolved.push({
          ...entry,
          kind: "choice",
          choices: handler.choices,
          currentValue: handler.value,
          disabled: Boolean(handler.disabled),
          run: handler.run,
          ...(handler.label !== undefined ? { label: handler.label } : {}),
          ...(handler.locale !== undefined ? { locale: handler.locale } : {}),
          ...(handler.labelArgs !== undefined ? { labelArgs: handler.labelArgs } : {}),
          ...(handler.showBind !== undefined ? { showBind: handler.showBind } : {}),
          ...(hasContext ? { context: contextVars } : {}),
        });
        continue;
      }
      resolved.push({
        ...entry,
        disabled: Boolean(handler.disabled),
        run: handler.run,
        ...(handler.label !== undefined ? { label: handler.label } : {}),
        ...(handler.locale !== undefined ? { locale: handler.locale } : {}),
        ...(handler.labelArgs !== undefined ? { labelArgs: handler.labelArgs } : {}),
        ...(handler.showBind !== undefined ? { showBind: handler.showBind } : {}),
        ...(handler.checked !== undefined ? { checked: handler.checked } : {}),
        ...(hasContext ? { context: contextVars } : {}),
      });
      continue;
    }
    resolved.push(hasContext ? { ...entry, context: contextVars } : entry);
  }
  return normalizeMenuItems(resolved);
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

function editableContextData(target, doc, view) {
  const editable = isEditableElement(target);
  const state = selectionState(target, editable, doc);
  if (state.editable) {
    return {
      scope: "editable",
      data: {
        commands: {
          cut: { disabled: state.readOnly || !state.hasSelection, run: () => performCut(editable, state.selectedText, doc, view) },
          copy: { disabled: !state.hasSelection, run: () => performCopy(editable, state.selectedText, doc, view) },
          paste: { disabled: state.readOnly, run: () => performPaste(editable, doc, view) },
          select_all: { disabled: !state.hasContent, run: () => performSelectAll(editable, doc) },
        },
      },
    };
  }
  if (state.hasSelection) {
    return {
      scope: "selection",
      data: {
        commands: {
          copy: { disabled: false, run: () => performCopy(null, state.selectedText, doc, view) },
        },
      },
    };
  }
  return null;
}

export function buildContextMenu(event, { contextMenus = null, baseContext = {}, t = (key) => key } = {}) {
  const target = event?.target ?? null;
  if (isTerminalElement(target)) return { items: [], context: { ...baseContext } };
  const doc = target?.ownerDocument ?? event?.view?.document ?? null;
  const view = doc?.defaultView ?? event?.view ?? null;
  const sections = [];
  const mergedContext = { ...baseContext };

  const textSection = editableContextData(target, doc, view);
  if (textSection) {
    const template = contextMenus?.[textSection.scope] ?? BuiltinContextMenus[textSection.scope];
    const resolved = resolveContextMenuEntries(template, textSection.data, {});
    if (resolved.length) sections.push(resolved);
  }

  const providers = collectContextProviders(target, event);
  for (let i = providers.length - 1; i >= 0; --i) {
    const { commands, ...vars } = providers[i].data ?? {};
    Object.assign(mergedContext, vars);
  }
  for (const provider of providers) {
    const template = contextMenus?.[provider.scope] ?? BuiltinContextMenus[provider.scope];
    if (!Array.isArray(template) || !template.length) continue;
    const { commands, ...vars } = provider.data ?? {};
    const resolved = resolveContextMenuEntries(template, { commands }, { ...baseContext, ...vars });
    if (resolved.length) sections.push(resolved);
  }

  const combined = [];
  for (const section of sections) {
    if (combined.length) combined.push("separator");
    combined.push(...section);
  }
  return { items: normalizeMenuItems(combined), context: mergedContext };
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
    context: options.context ?? null,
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

export function watchContextMenu(target, t, getOptions = null) {
  const onContextMenu = (event) => {
    if (event.defaultPrevented) return;
    if (event.target?.closest?.(".wgui-context-menu, .titlebar-menu-list")) {
      event.preventDefault();
      return;
    }
    const extra = typeof getOptions === "function" ? getOptions(event) : (getOptions ?? {});
    const { items, context } = buildContextMenu(event, { ...extra, t });
    if (items.length) openContextMenu(event, items, { label: t?.("context_menu.aria") ?? "context_menu.aria", context });
    else closeContextMenu();
  };
  target.addEventListener("contextmenu", onContextMenu);
  return () => target.removeEventListener("contextmenu", onContextMenu);
}
