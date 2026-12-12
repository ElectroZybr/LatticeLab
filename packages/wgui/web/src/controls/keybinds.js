import { shallowRef } from "vue";
import {
  findContextCommand,
  isContextMenuOpen,
  isEditableElement,
  isTerminalElement,
  performCopy,
  performCut,
  performPaste,
  performSelectAll,
  selectionState,
} from "./contextMenu.js";

const DefaultWebBinds = Object.freeze({
  cut: "Mod+KeyX",
  copy: "Mod+KeyC",
  paste: "Mod+KeyV",
  select_all: "Mod+KeyA",
  copy_path: "Mod+Shift+KeyC",
  paste_link: "Mod+Shift+KeyV",
  focus_left: "Alt+ArrowLeft",
  focus_right: "Alt+ArrowRight",
  focus_up: "Alt+ArrowUp",
  focus_down: "Alt+ArrowDown",
  focus_next_panel: "F6",
  focus_prev_panel: "Shift+F6",
  next_tab: "Mod+PageDown",
  prev_tab: "Mod+PageUp",
  focus_search: "Mod+KeyF",
  ui_zoom_in: "Mod+Equal, Mod+NumpadAdd",
  ui_zoom_out: "Mod+Minus, Mod+NumpadSubtract",
  ui_zoom_reset: "Mod+Digit0, Mod+Numpad0",
  ui_zoom: "Mod+MouseWheel",
});

export const WebEditVerbs = Object.freeze(["cut", "copy", "paste", "select_all"]);
const WebContextVerbs = Object.freeze(["copy_path", "paste_link"]);
export const WebZoomVerbs = Object.freeze(["ui_zoom_in", "ui_zoom_out", "ui_zoom_reset"]);
export const WebNavVerbs = Object.freeze([
  "focus_left", "focus_right", "focus_up", "focus_down",
  "focus_next_panel", "focus_prev_panel", "next_tab", "prev_tab", "focus_search",
]);

const ModifierMap = Object.freeze({
  Control: "ctrl",
  ControlLeft: "ctrl",
  ControlRight: "ctrl",
  Ctrl: "ctrl",
  Shift: "shift",
  ShiftLeft: "shift",
  ShiftRight: "shift",
  Alt: "alt",
  AltLeft: "alt",
  AltRight: "alt",
  Meta: "meta",
  MetaLeft: "meta",
  MetaRight: "meta",
});

const GenericModifiers = new Set(["Control", "Shift", "Alt", "Meta"]);
const KeyLabelMap = Object.freeze({
  Escape: "Esc",
  Delete: "Del",
  ArrowUp: "↑",
  ArrowDown: "↓",
  ArrowLeft: "←",
  ArrowRight: "→",
  Minus: "-",
  Equal: "=",
  BracketLeft: "[",
  BracketRight: "]",
  Backslash: "\\",
  Semicolon: ";",
  Quote: "'",
  Backquote: "`",
  Comma: ",",
  Period: ".",
  Slash: "/",
});

export const routerBinds = shallowRef(new Map());

/** @param {Window | null} [view] */
export function isMac(view = globalThis.window) {
  return /mac/i.test(view?.navigator?.userAgent ?? "");
}

function parseSingleChain(raw, mac) {
  const parts = raw.split("+").map((token) => token.trim()).filter(Boolean);
  if (!parts.length) return null;
  const chain = { ctrl: false, alt: false, shift: false, meta: false, code: "", mouse: false, mouseTrigger: "" };
  for (const token of parts) {
    if (token.startsWith("Mouse")) {
      chain.mouse = true;
      chain.mouseTrigger = token;
      continue;
    }
    if (token === "Mod") {
      chain[mac ? "meta" : "ctrl"] = true;
      continue;
    }
    const mod = ModifierMap[token];
    if (mod) {
      chain[mod] = true;
      if (!chain.code) chain.code = token;
      continue;
    }
    if (!chain.code || GenericModifiers.has(chain.code) || ModifierMap[chain.code]) chain.code = token;
  }
  return chain.mouse || chain.code ? chain : null;
}

export function parseTriggerExpression(expression, { mac = false } = {}) {
  if (typeof expression !== "string" || !expression.trim()) return [];
  const chains = [];
  for (const raw of expression.split(",")) {
    const trimmed = raw.trim();
    if (!trimmed) continue;
    const parsed = parseSingleChain(trimmed, mac);
    if (parsed) chains.push(parsed);
  }
  return chains;
}

export function matchesKeyEvent(event, chain) {
  if (!event || !chain || chain.mouse || !chain.code) return false;
  if (Boolean(event.ctrlKey) !== chain.ctrl || Boolean(event.altKey) !== chain.alt ||
      Boolean(event.shiftKey) !== chain.shift || Boolean(event.metaKey) !== chain.meta)
    return false;
  if (event.code === chain.code) return true;
  return GenericModifiers.has(chain.code) && event.key === chain.code;
}

export function matchesExpression(event, expression, options = {}) {
  return parseTriggerExpression(expression, options).some((chain) => matchesKeyEvent(event, chain));
}

function matchesWheelEvent(event, chain) {
  if (!event || !chain || chain.mouseTrigger !== "MouseWheel") return false;
  return Boolean(event.ctrlKey) === chain.ctrl && Boolean(event.altKey) === chain.alt &&
    Boolean(event.shiftKey) === chain.shift && Boolean(event.metaKey) === chain.meta;
}

export function matchesWheelExpression(event, expression, options = {}) {
  return parseTriggerExpression(expression, options).some((chain) => matchesWheelEvent(event, chain));
}

function keyDisplayName(code) {
  if (code.startsWith("Key") && code.length === 4) return code.slice(3);
  if (code.startsWith("Digit") && code.length === 6) return code.slice(5);
  if (code.startsWith("Numpad")) return `Num${code.slice(6)}`;
  return KeyLabelMap[code] ?? code;
}

export function formatShortcut(expression, { mac = false } = {}) {
  const [chain] = parseTriggerExpression(expression, { mac });
  if (!chain || chain.mouse || !chain.code) return "";
  if (mac) {
    const mods = `${chain.ctrl ? "⌃" : ""}${chain.alt ? "⌥" : ""}${chain.shift ? "⇧" : ""}${chain.meta ? "⌘" : ""}`;
    return GenericModifiers.has(chain.code) ? mods : `${mods}${keyDisplayName(chain.code)}`;
  }
  const mods = [];
  if (chain.ctrl) mods.push("Ctrl");
  if (chain.alt) mods.push("Alt");
  if (chain.shift) mods.push("Shift");
  if (chain.meta) mods.push("Meta");
  if (!GenericModifiers.has(chain.code)) mods.push(keyDisplayName(chain.code));
  return mods.join("+");
}

export function effectiveBind(verb) {
  const binds = routerBinds.value;
  return binds.has(verb) ? binds.get(verb) : (DefaultWebBinds[verb] ?? "");
}

export function hasRuntimeKeyBind(event, view = event?.view) {
  const mac = isMac(view);
  for (const [verb, expression] of routerBinds.value) {
    if (WebEditVerbs.includes(verb) || WebContextVerbs.includes(verb) || WebNavVerbs.includes(verb) ||
        WebZoomVerbs.includes(verb) || verb === "ui_zoom")
      continue;
    if (matchesExpression(event, expression, { mac })) return true;
  }
  return false;
}

function runWebEditVerb(verb, event, editable, state, doc, view) {
  if (verb === "cut") {
    if (editable && !state.readOnly && state.hasSelection) performCut(editable, state.selectedText, doc, view);
    return Boolean(editable);
  }
  if (verb === "copy") {
    if (state.hasSelection) performCopy(editable, state.selectedText, doc, view);
    return Boolean(editable || state.hasSelection);
  }
  if (verb === "paste") {
    if (editable && !state.readOnly) performPaste(editable, doc, view);
    return Boolean(editable);
  }
  if (verb === "select_all") {
    if (editable && state.hasContent) performSelectAll(editable, doc);
    return Boolean(editable);
  }
  return false;
}

function handleWebKeydown(event, onAction) {
  const view = event.view ?? event.target?.ownerDocument?.defaultView ?? globalThis.window;
  if (event.defaultPrevented || isContextMenuOpen(view)) return;
  const mac = isMac(view);
  const zoomVerb = WebZoomVerbs.find((verb) => matchesExpression(event, effectiveBind(verb), { mac }));
  if (zoomVerb && !(event.repeat && zoomVerb === "ui_zoom_reset") && onAction?.(zoomVerb, event)) {
    event.preventDefault();
    event.stopPropagation();
    return;
  }
  if (event.repeat) return;
  const terminal = isTerminalElement(event.target);
  const nav = WebNavVerbs.find((verb) => matchesExpression(event, effectiveBind(verb), { mac }));
  if (nav && !(terminal && nav === "focus_search") && onAction?.(nav, event)) {
    event.preventDefault();
    event.stopPropagation();
    return;
  }
  if (terminal) return;
  if (matchesExpression(event, effectiveBind("copy_path"), { mac })) {
    const found = findContextCommand(event.target, ["copy_axis_path", "copy_path"]);
    if (found) {
      found.command.run();
      event.preventDefault();
      event.stopPropagation();
      return;
    }
  }
  if (matchesExpression(event, effectiveBind("paste_link"), { mac })) {
    const found = findContextCommand(event.target, ["paste_link"]);
    if (found) {
      found.command.run();
      event.preventDefault();
      event.stopPropagation();
      return;
    }
  }
  const doc = event.target?.ownerDocument ?? view?.document ?? null;
  const editable = isEditableElement(event.target);
  const state = selectionState(event.target, editable, doc);

  const matched = WebEditVerbs.find((verb) => matchesExpression(event, effectiveBind(verb), { mac }));
  if (matched) {
    if (runWebEditVerb(matched, event, editable, state, doc, view)) {
      event.preventDefault();
      event.stopPropagation();
    }
    return;
  }

  const overriddenDefault = WebEditVerbs.find(
    (verb) => routerBinds.value.has(verb) && matchesExpression(event, DefaultWebBinds[verb], { mac }),
  );
  if (overriddenDefault && (editable || (overriddenDefault === "copy" && state.hasSelection))) {
    event.preventDefault();
  }
}

function handleWebWheel(event, onAction) {
  const view = event.view ?? event.target?.ownerDocument?.defaultView ?? globalThis.window;
  if (event.defaultPrevented || isContextMenuOpen(view) || !event.deltaY) return;
  const mac = isMac(view);
  if (!matchesWheelExpression(event, effectiveBind("ui_zoom"), { mac })) return;
  if (onAction?.(event.deltaY < 0 ? "ui_zoom_in" : "ui_zoom_out", event)) {
    event.preventDefault();
    event.stopPropagation();
  }
}

const WheelListenOptions = Object.freeze({ capture: true, passive: false });

export function watchWebKeybinds(target, onAction = null) {
  const onKeydown = (event) => handleWebKeydown(event, onAction);
  const onWheel = (event) => handleWebWheel(event, onAction);
  target.addEventListener("keydown", onKeydown, true);
  target.addEventListener("wheel", onWheel, WheelListenOptions);
  return () => {
    target.removeEventListener("keydown", onKeydown, true);
    target.removeEventListener("wheel", onWheel, WheelListenOptions);
  };
}

export function syncRouterBinds(clientInstance) {
  let lastRevision = -1;
  let lastKey = "";

  const clear = () => {
    lastRevision = -1;
    lastKey = "";
    if (routerBinds.value.size) routerBinds.value = new Map();
  };

  const apply = () => {
    const state = clientInstance.getState();
    if (!state.connected) {
      clear();
      return;
    }
    const revision = state.bindsRevision ?? 0;
    const binds = state.binds ?? {};
    const entries = Object.entries(binds).filter(([, triggers]) => typeof triggers === "string");
    const key = JSON.stringify(entries);
    if (revision === lastRevision && key === lastKey) return;
    lastRevision = revision;
    lastKey = key;
    routerBinds.value = new Map(entries);
  };

  const unsubscribe = clientInstance.subscribe(apply);
  apply();
  return () => {
    unsubscribe();
    clear();
  };
}
