import assert from "node:assert/strict";
import { test } from "node:test";
import { defaultContextMenuItems, isContextMenuOpen, closeContextMenu, registerContextMenu } from "../src/controls/contextMenu.js";
import {
  effectiveBind,
  formatShortcut,
  hasRuntimeKeyBind,
  matchesKeyEvent,
  matchesWheelExpression,
  parseTriggerExpression,
  routerBinds,
  syncRouterBinds,
  watchWebKeybinds,
  WebNavVerbs,
  WebZoomVerbs,
} from "../src/controls/keybinds.js";

test("parseTriggerExpression and matchesKeyEvent handle Mod alias, lists, and layout-independent codes", () => {
  const linuxChains = parseTriggerExpression("Mod+KeyC, Control+Insert", { mac: false });
  assert.equal(linuxChains.length, 2);
  assert.equal(linuxChains[0].ctrl, true);
  assert.equal(linuxChains[0].meta, false);
  assert.equal(linuxChains[0].code, "KeyC");

  const macChains = parseTriggerExpression("Mod+KeyC", { mac: true });
  assert.equal(macChains[0].ctrl, false);
  assert.equal(macChains[0].meta, true);

  assert.equal(
    matchesKeyEvent({ code: "KeyC", key: "с", ctrlKey: true, altKey: false, shiftKey: false, metaKey: false }, linuxChains[0]),
    true,
  );
  assert.equal(
    matchesKeyEvent({ code: "KeyC", key: "c", ctrlKey: false, altKey: false, shiftKey: false, metaKey: false }, linuxChains[0]),
    false,
  );
  assert.equal(parseTriggerExpression("MouseDelta+MouseLeft")[0].mouse, true);
});

test("formatShortcut formats OS-aware labels and empty unbound strings", () => {
  assert.equal(formatShortcut("Mod+KeyC", { mac: false }), "Ctrl+C");
  assert.equal(formatShortcut("Mod+Shift+KeyZ", { mac: false }), "Ctrl+Shift+Z");
  assert.equal(formatShortcut("Mod+KeyC", { mac: true }), "⌘C");
  assert.equal(formatShortcut("Mod+Shift+KeyZ", { mac: true }), "⇧⌘Z");
  assert.equal(formatShortcut("", { mac: false }), "");
  assert.equal(formatShortcut("MouseDelta+MouseLeft", { mac: false }), "");
});

test("effectiveBind falls back to web defaults and honors empty unbind overrides", () => {
  routerBinds.value = new Map();
  assert.equal(effectiveBind("copy"), "Mod+KeyC");
  assert.equal(effectiveBind("unknown"), "");

  routerBinds.value = new Map([
    ["copy", "Alt+KeyC"],
    ["paste", ""],
    ["quit", "Mod+KeyQ"],
  ]);
  assert.equal(effectiveBind("copy"), "Alt+KeyC");
  assert.equal(effectiveBind("paste"), "");
  assert.equal(hasRuntimeKeyBind({ code: "KeyQ", ctrlKey: true, altKey: false, shiftKey: false, metaKey: false }, { navigator: { userAgent: "Linux" } }), true);
  assert.equal(hasRuntimeKeyBind({ code: "KeyC", altKey: true, ctrlKey: false, shiftKey: false, metaKey: false }, { navigator: { userAgent: "Linux" } }), false);
  routerBinds.value = new Map();
});

test("watchWebKeybinds runs rebound edit shortcuts, blocks moved defaults, and updates ContextMenu shortcuts", () => {
  closeContextMenu();
  const copied = [];
  const doc = {
    activeElement: null,
    getSelection: () => ({ toString: () => "" }),
  };
  const view = {
    navigator: { userAgent: "Linux" },
    wguiEdit: { copy: () => copied.push("copy") },
  };
  doc.defaultView = view;

  const input = {
    tagName: "INPUT",
    type: "text",
    value: "hello",
    selectionStart: 0,
    selectionEnd: 5,
    ownerDocument: doc,
    focus() { doc.activeElement = this; },
    closest: (selector) => (selector.includes("input") ? input : null),
  };

  routerBinds.value = new Map([["copy", "Alt+KeyC"]]);

  const menuItems = defaultContextMenuItems({ target: input });
  assert.equal(menuItems.find((item) => item.id === "copy")?.shortcut, "Alt+C");

  const listeners = new Map();
  const fakeWindow = {
    addEventListener: (name, fn, capture) => listeners.set(`${name}:${capture}`, fn),
    removeEventListener: (name, _fn, capture) => listeners.delete(`${name}:${capture}`),
  };
  const stop = watchWebKeybinds(fakeWindow);
  const onKeydown = listeners.get("keydown:true");

  let prevented = false;
  let stopped = false;
  onKeydown({
    code: "KeyC",
    altKey: true,
    ctrlKey: false,
    shiftKey: false,
    metaKey: false,
    target: input,
    view,
    preventDefault: () => { prevented = true; },
    stopPropagation: () => { stopped = true; },
  });
  assert.equal(prevented, true);
  assert.equal(stopped, true);
  assert.deepEqual(copied, ["copy"]);

  let defaultBlocked = false;
  onKeydown({
    code: "KeyC",
    altKey: false,
    ctrlKey: true,
    shiftKey: false,
    metaKey: false,
    target: input,
    view,
    preventDefault: () => { defaultBlocked = true; },
    stopPropagation: () => {},
  });
  assert.equal(defaultBlocked, true);
  assert.equal(copied.length, 1);

  assert.equal(isContextMenuOpen(), false);
  stop();
  routerBinds.value = new Map();
});

test("syncRouterBinds mirrors snapshot binds and clears on disconnect or stop", () => {
  const listeners = new Set();
  let state = {
    connected: true,
    bindsRevision: 1,
    binds: { cut: "Mod+KeyX", copy: "Alt+KeyC", quit: "Mod+KeyQ" },
  };
  const fakeClient = {
    getState: () => state,
    subscribe: (fn) => {
      listeners.add(fn);
      return () => listeners.delete(fn);
    },
  };
  const emit = () => {
    for (const fn of listeners) fn();
  };

  const stop = syncRouterBinds(fakeClient);
  assert.equal(effectiveBind("copy"), "Alt+KeyC");
  assert.equal(effectiveBind("quit"), "Mod+KeyQ");

  state = { ...state, bindsRevision: 2, binds: { copy: "", paste: "Shift+Insert" } };
  emit();
  assert.equal(effectiveBind("copy"), "");
  assert.equal(effectiveBind("paste"), "Shift+Insert");

  state = { ...state, connected: false };
  emit();
  assert.equal(routerBinds.value.size, 0);
  assert.equal(effectiveBind("copy"), "Mod+KeyC");

  stop();
  routerBinds.value = new Map();
});

test("WebNavVerbs have defaults, are skipped by hasRuntimeKeyBind, and invoke watchWebKeybinds callback", () => {
  closeContextMenu();
  routerBinds.value = new Map([
    ["focus_right", "Alt+ArrowRight"],
    ["focus_next_panel", "F6"],
    ["focus_search", "Mod+KeyF"],
    ["quit", "Mod+KeyQ"],
  ]);
  assert.equal(WebNavVerbs.includes("focus_right"), true);
  assert.equal(effectiveBind("focus_left"), "Alt+ArrowLeft");
  assert.equal(effectiveBind("focus_next_panel"), "F6");
  assert.equal(
    hasRuntimeKeyBind({ code: "ArrowRight", altKey: true, ctrlKey: false, shiftKey: false, metaKey: false }, { navigator: { userAgent: "Linux" } }),
    false,
  );
  assert.equal(
    hasRuntimeKeyBind({ code: "F6", altKey: false, ctrlKey: false, shiftKey: false, metaKey: false }, { navigator: { userAgent: "Linux" } }),
    false,
  );

  const actions = [];
  const listeners = new Map();
  const fakeWindow = {
    navigator: { userAgent: "Linux" },
    addEventListener: (name, fn, capture) => listeners.set(`${name}:${capture}`, fn),
    removeEventListener: (name, _fn, capture) => listeners.delete(`${name}:${capture}`),
  };
  const stop = watchWebKeybinds(fakeWindow, (verb) => {
    actions.push(verb);
    return true;
  });
  const onKeydown = listeners.get("keydown:true");

  let prevented = false;
  let stopped = false;
  onKeydown({
    code: "F6",
    altKey: false,
    ctrlKey: false,
    shiftKey: false,
    metaKey: false,
    view: fakeWindow,
    preventDefault: () => { prevented = true; },
    stopPropagation: () => { stopped = true; },
  });
  assert.deepEqual(actions, ["focus_next_panel"]);
  assert.equal(prevented, true);
  assert.equal(stopped, true);

  routerBinds.value = new Map([["focus_next_panel", ""]]);
  onKeydown({
    code: "F6",
    altKey: false,
    ctrlKey: false,
    shiftKey: false,
    metaKey: false,
    view: fakeWindow,
    preventDefault: () => {},
    stopPropagation: () => {},
  });
  assert.deepEqual(actions, ["focus_next_panel"]);

  stop();
  routerBinds.value = new Map();
});

test("terminal elements bypass WebEditVerbs, focus_search, and defaultContextMenuItems while keeping focus navigation", () => {
  closeContextMenu();
  const doc = { activeElement: null, getSelection: () => ({ toString: () => "" }) };
  const view = { navigator: { userAgent: "Linux" } };
  doc.defaultView = view;

  const terminalTextarea = {
    tagName: "TEXTAREA",
    value: "",
    ownerDocument: doc,
    closest: (selector) => {
      if (selector.includes("[data-wgui-terminal]")) return terminalTextarea;
      if (selector.includes("textarea")) return terminalTextarea;
      return null;
    },
  };

  assert.deepEqual(defaultContextMenuItems({ target: terminalTextarea }), []);

  const navActions = [];
  const listeners = new Map();
  const fakeWindow = {
    navigator: { userAgent: "Linux" },
    addEventListener: (name, fn, capture) => listeners.set(`${name}:${capture}`, fn),
    removeEventListener: (name, _fn, capture) => listeners.delete(`${name}:${capture}`),
  };
  const stop = watchWebKeybinds(fakeWindow, (verb) => {
    navActions.push(verb);
    return true;
  });
  const onKeydown = listeners.get("keydown:true");

  // Ctrl+C must not be prevented/intercepted as WebEditVerb copy inside terminal.
  let copyPrevented = false;
  onKeydown({
    code: "KeyC",
    ctrlKey: true,
    altKey: false,
    shiftKey: false,
    metaKey: false,
    target: terminalTextarea,
    view,
    preventDefault: () => { copyPrevented = true; },
    stopPropagation: () => {},
  });
  assert.equal(copyPrevented, false);

  // Ctrl+F must not be intercepted as focus_search inside terminal.
  let searchPrevented = false;
  onKeydown({
    code: "KeyF",
    ctrlKey: true,
    altKey: false,
    shiftKey: false,
    metaKey: false,
    target: terminalTextarea,
    view,
    preventDefault: () => { searchPrevented = true; },
    stopPropagation: () => {},
  });
  assert.equal(searchPrevented, false);
  assert.deepEqual(navActions, []);

  // F6 (focus_next_panel) still navigates out of the terminal.
  let f6Prevented = false;
  onKeydown({
    code: "F6",
    ctrlKey: false,
    altKey: false,
    shiftKey: false,
    metaKey: false,
    target: terminalTextarea,
    view,
    preventDefault: () => { f6Prevented = true; },
    stopPropagation: () => {},
  });
  assert.equal(f6Prevented, true);
  assert.deepEqual(navActions, ["focus_next_panel"]);

  stop();
});

test("copy_path and paste_link dispatch to registered context providers and respect router overrides", () => {
  closeContextMenu();
  routerBinds.value = new Map();
  const calls = [];
  const doc = { activeElement: null, getSelection: () => ({ toString: () => "" }) };
  const view = { navigator: { userAgent: "Linux" } };
  doc.defaultView = view;

  const row = {
    ownerDocument: doc,
    parentElement: null,
    closest: () => null,
  };
  const axisInput = {
    tagName: "INPUT",
    type: "text",
    value: "1.5",
    ownerDocument: doc,
    parentElement: row,
    closest: (selector) => (selector.includes("input") ? axisInput : null),
  };

  const stopReg = registerContextMenu(row, "param", ({ target }) => ({
    commands: {
      copy_axis_path: { hidden: target !== axisInput, run: () => calls.push("copy_axis") },
      copy_path: { run: () => calls.push("copy_row") },
      paste_link: { run: () => calls.push("paste_link") },
    },
  }));

  const listeners = new Map();
  const fakeWindow = {
    navigator: { userAgent: "Linux" },
    addEventListener: (name, fn, capture) => listeners.set(`${name}:${capture}`, fn),
    removeEventListener: (name, _fn, capture) => listeners.delete(`${name}:${capture}`),
  };
  const stopKeys = watchWebKeybinds(fakeWindow);
  const onKeydown = listeners.get("keydown:true");

  let prevented = false;
  onKeydown({
    code: "KeyC",
    ctrlKey: true,
    shiftKey: true,
    altKey: false,
    metaKey: false,
    target: axisInput,
    view,
    preventDefault: () => { prevented = true; },
    stopPropagation: () => {},
  });
  assert.equal(prevented, true);
  assert.deepEqual(calls, ["copy_axis"]);

  routerBinds.value = new Map([["paste_link", "Alt+KeyV"]]);
  onKeydown({
    code: "KeyV",
    ctrlKey: false,
    shiftKey: false,
    altKey: true,
    metaKey: false,
    target: row,
    view,
    preventDefault: () => {},
    stopPropagation: () => {},
  });
  assert.deepEqual(calls, ["copy_axis", "paste_link"]);

  stopKeys();
  stopReg();
  routerBinds.value = new Map();
});

test("WebZoomVerbs and ui_zoom wheel binds match Mod+Equal/Minus/Digit0 and Mod+MouseWheel across repeat and terminals", () => {
  closeContextMenu();
  routerBinds.value = new Map([
    ["ui_zoom_in", "Mod+Equal, Mod+NumpadAdd"],
    ["ui_zoom_out", "Mod+Minus, Mod+NumpadSubtract"],
    ["ui_zoom_reset", "Mod+Digit0, Mod+Numpad0"],
    ["ui_zoom", "Mod+MouseWheel"],
  ]);
  assert.equal(WebZoomVerbs.includes("ui_zoom_in"), true);
  assert.equal(
    hasRuntimeKeyBind({ code: "Equal", ctrlKey: true, altKey: false, shiftKey: false, metaKey: false }, { navigator: { userAgent: "Linux" } }),
    false,
  );
  assert.equal(
    matchesWheelExpression({ deltaY: -120, ctrlKey: true, altKey: false, shiftKey: false, metaKey: false }, effectiveBind("ui_zoom"), { mac: false }),
    true,
  );
  assert.equal(
    matchesWheelExpression({ deltaY: -120, ctrlKey: false, altKey: false, shiftKey: false, metaKey: false }, effectiveBind("ui_zoom"), { mac: false }),
    false,
  );

  const actions = [];
  const listeners = new Map();
  const fakeWindow = {
    navigator: { userAgent: "Linux" },
    addEventListener: (name, fn, opts) => listeners.set(name, { fn, opts }),
    removeEventListener: (name) => listeners.delete(name),
  };
  const doc = { activeElement: null, defaultView: fakeWindow };
  const terminalTextarea = {
    tagName: "TEXTAREA",
    ownerDocument: doc,
    closest: (selector) => (selector.includes("[data-wgui-terminal]") ? terminalTextarea : null),
  };

  const stop = watchWebKeybinds(fakeWindow, (verb) => {
    actions.push(verb);
    return true;
  });
  const onKeydown = listeners.get("keydown").fn;
  const wheelEntry = listeners.get("wheel");
  assert.deepEqual(wheelEntry.opts, { capture: true, passive: false });

  let keyPrevented = false;
  onKeydown({
    code: "Equal",
    repeat: true,
    ctrlKey: true,
    altKey: false,
    shiftKey: false,
    metaKey: false,
    target: terminalTextarea,
    view: fakeWindow,
    preventDefault: () => { keyPrevented = true; },
    stopPropagation: () => {},
  });
  assert.equal(keyPrevented, true);

  let resetRepeatPrevented = false;
  onKeydown({
    code: "Digit0",
    repeat: true,
    ctrlKey: true,
    altKey: false,
    shiftKey: false,
    metaKey: false,
    target: terminalTextarea,
    view: fakeWindow,
    preventDefault: () => { resetRepeatPrevented = true; },
    stopPropagation: () => {},
  });
  assert.equal(resetRepeatPrevented, false);

  let wheelPrevented = false;
  let wheelStopped = false;
  wheelEntry.fn({
    deltaY: -100,
    ctrlKey: true,
    altKey: false,
    shiftKey: false,
    metaKey: false,
    view: fakeWindow,
    preventDefault: () => { wheelPrevented = true; },
    stopPropagation: () => { wheelStopped = true; },
  });
  wheelEntry.fn({
    deltaY: 100,
    ctrlKey: true,
    altKey: false,
    shiftKey: false,
    metaKey: false,
    view: fakeWindow,
    preventDefault: () => {},
    stopPropagation: () => {},
  });
  assert.equal(wheelPrevented, true);
  assert.equal(wheelStopped, true);

  let plainWheelPrevented = false;
  wheelEntry.fn({
    deltaY: -100,
    ctrlKey: false,
    altKey: false,
    shiftKey: false,
    metaKey: false,
    view: fakeWindow,
    preventDefault: () => { plainWheelPrevented = true; },
    stopPropagation: () => {},
  });
  assert.equal(plainWheelPrevented, false);

  routerBinds.value = new Map([["ui_zoom", ""]]);
  wheelEntry.fn({
    deltaY: -100,
    ctrlKey: true,
    altKey: false,
    shiftKey: false,
    metaKey: false,
    view: fakeWindow,
    preventDefault: () => { plainWheelPrevented = true; },
    stopPropagation: () => {},
  });
  assert.equal(plainWheelPrevented, false);
  assert.deepEqual(actions, ["ui_zoom_in", "ui_zoom_in", "ui_zoom_out"]);

  stop();
  routerBinds.value = new Map();
});
