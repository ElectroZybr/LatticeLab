import assert from "node:assert/strict";
import { test } from "node:test";
import {
  activeContextMenu,
  boundaryMenuIndex,
  buildContextMenu,
  closeContextMenu,
  defaultContextMenuItems,
  findContextCommand,
  isContextMenuOpen,
  nextMenuIndex,
  normalizeLinkPath,
  normalizeMenuItems,
  openContextMenu,
  placeMenu,
  registerContextMenu,
  resolveContextMenuEntries,
  watchContextMenu,
} from "../src/controls/contextMenu.js";

test("normalizeMenuItems drops invalid entries and collapses outer/duplicate separators", () => {
  const items = normalizeMenuItems([
    "separator",
    null,
    { label: "" },
    { label: "Cut", shortcut: "Ctrl+X" },
    "separator",
    { separator: true },
    { type: "separator" },
    { label: "Copy", disabled: true, danger: true },
    { separator: true },
  ]);
  assert.deepEqual(items, [
    { id: undefined, label: "Cut", action: undefined, disabled: false, shortcut: "Ctrl+X", checked: undefined, danger: false },
    { separator: true },
    { id: undefined, label: "Copy", action: undefined, disabled: true, shortcut: undefined, checked: undefined, danger: true },
  ]);
});

test("placeMenu flips near right and bottom edges and clamps oversized menus", () => {
  assert.deepEqual(
    placeMenu(100, 120, { width: 180, height: 140 }, { width: 800, height: 600 }),
    { left: 100, top: 120 },
  );
  assert.deepEqual(
    placeMenu(760, 560, { width: 180, height: 140 }, { width: 800, height: 600 }),
    { left: 580, top: 420 },
  );
  assert.deepEqual(
    placeMenu(10, 10, { width: 900, height: 700 }, { width: 400, height: 300 }),
    { left: 4, top: 4 },
  );
});

test("nextMenuIndex and boundaryMenuIndex wrap and skip separators and disabled items", () => {
  const items = normalizeMenuItems([
    { label: "Cut", disabled: true },
    "separator",
    { label: "Copy" },
    { label: "Paste", disabled: true },
    { label: "Select All" },
  ]);
  assert.equal(boundaryMenuIndex(items, false), 2);
  assert.equal(boundaryMenuIndex(items, true), 4);
  assert.equal(nextMenuIndex(items, -1, 1), 2);
  assert.equal(nextMenuIndex(items, 2, 1), 4);
  assert.equal(nextMenuIndex(items, 4, 1), 2);
  assert.equal(nextMenuIndex(items, 2, -1), 4);

  const allDisabled = [{ label: "Disabled", disabled: true }, { separator: true }];
  assert.equal(boundaryMenuIndex(allDisabled), -1);
  assert.equal(nextMenuIndex(allDisabled, -1, 1), -1);
});

function makeInput({ value = "", selectionStart = 0, selectionEnd = 0, type = "text", readOnly = false, disabled = false } = {}) {
  const edited = [];
  const doc = {
    activeElement: null,
    getSelection: () => ({ toString: () => "" }),
    execCommand: () => false,
  };
  const view = {
    navigator: { userAgent: "Linux" },
    wguiEdit: {
      cut: () => edited.push("cut"),
      copy: () => edited.push("copy"),
      paste: () => edited.push("paste"),
      selectAll: () => edited.push("selectAll"),
    },
  };
  doc.defaultView = view;
  const input = {
    tagName: "INPUT",
    type,
    value,
    selectionStart,
    selectionEnd,
    readOnly,
    disabled,
    ownerDocument: doc,
    focused: false,
    selectedAll: false,
    focus() {
      this.focused = true;
      doc.activeElement = this;
    },
    select() {
      this.selectedAll = true;
    },
    closest: (selector) => (selector.includes("input") ? input : null),
  };
  return { input, doc, view, edited };
}

test("defaultContextMenuItems builds edit actions for inputs and selection", () => {
  const { input: withSelection, edited } = makeInput({ value: "hello", selectionStart: 1, selectionEnd: 4 });
  const items = defaultContextMenuItems({ target: withSelection });
  assert.deepEqual(
    items.map((item) => (item === "separator" ? "separator" : [item.id, item.disabled, item.shortcut])),
    [
      ["cut", false, "Ctrl+X"],
      ["copy", false, "Ctrl+C"],
      ["paste", false, "Ctrl+V"],
      "separator",
      ["selectAll", false, "Ctrl+A"],
    ],
  );
  items[0].action();
  items[1].action();
  items[2].action();
  items[4].action();
  assert.deepEqual(edited, ["cut", "copy", "paste"]);
  assert.equal(withSelection.selectedAll, true);

  const { input: empty } = makeInput({ value: "" });
  assert.deepEqual(
    defaultContextMenuItems({ target: empty }).filter((item) => item !== "separator").map((item) => [item.id, item.disabled]),
    [["cut", true], ["copy", true], ["paste", false], ["selectAll", true]],
  );

  const { input: readOnly } = makeInput({ value: "abc", selectionStart: 0, selectionEnd: 3, readOnly: true });
  assert.deepEqual(
    defaultContextMenuItems({ target: readOnly }).filter((item) => item !== "separator").map((item) => [item.id, item.disabled]),
    [["cut", true], ["copy", false], ["paste", true], ["selectAll", false]],
  );

  const { input: checkbox } = makeInput({ type: "checkbox" });
  assert.deepEqual(defaultContextMenuItems({ target: checkbox }), []);

  const copied = [];
  const doc = {
    getSelection: () => ({ toString: () => "selected text" }),
    defaultView: { navigator: { userAgent: "Mac" }, wguiEdit: { copy: () => copied.push("copy") } },
  };
  const plainTarget = { ownerDocument: doc, closest: () => null };
  const selectionItems = defaultContextMenuItems({ target: plainTarget });
  assert.equal(selectionItems.length, 1);
  assert.equal(selectionItems[0].id, "copy");
  assert.equal(selectionItems[0].shortcut, "⌘C");
  selectionItems[0].action();
  assert.deepEqual(copied, ["copy"]);
});

test("openContextMenu, closeContextMenu, and watchContextMenu manage state and preventDefault", () => {
  closeContextMenu();
  assert.equal(isContextMenuOpen(), false);

  let prevented = false;
  const view = { id: "main" };
  const target = { ownerDocument: { defaultView: view } };
  const opened = openContextMenu(
    { clientX: 40, clientY: 50, target, preventDefault: () => { prevented = true; } },
    [{ label: "Action" }],
    { label: "Custom" },
  );
  assert.equal(opened, true);
  assert.equal(prevented, true);
  assert.equal(isContextMenuOpen(view), true);
  assert.equal(isContextMenuOpen({ id: "other" }), false);
  assert.equal(activeContextMenu.value.label, "Custom");

  assert.equal(openContextMenu({ clientX: 0, clientY: 0 }, ["separator"]), false);
  assert.equal(isContextMenuOpen(), false);

  const listeners = new Map();
  const fakeWindow = {
    addEventListener: (name, fn) => listeners.set(name, fn),
    removeEventListener: (name) => listeners.delete(name),
  };
  const stop = watchContextMenu(fakeWindow);
  const handler = listeners.get("contextmenu");
  assert.equal(typeof handler, "function");

  const { input } = makeInput({ value: "42", selectionStart: 0, selectionEnd: 2 });
  let defaultPrevented = false;
  handler({
    clientX: 10,
    clientY: 20,
    target: input,
    defaultPrevented: false,
    preventDefault: () => { defaultPrevented = true; },
  });
  assert.equal(defaultPrevented, true);
  assert.equal(isContextMenuOpen(input.ownerDocument.defaultView), true);

  handler({
    clientX: 10,
    clientY: 20,
    target: { closest: () => null, ownerDocument: { defaultView: fakeWindow, getSelection: () => ({ toString: () => "" }) } },
    defaultPrevented: false,
    preventDefault: () => {},
  });
  assert.equal(isContextMenuOpen(), false);

  handler({
    clientX: 10,
    clientY: 20,
    target: input,
    defaultPrevented: true,
    preventDefault: () => {},
  });
  assert.equal(isContextMenuOpen(), false);

  stop();
  assert.equal(listeners.has("contextmenu"), false);
});

test("normalizeLinkPath accepts root-relative and link-prefixed paths only", () => {
  assert.equal(normalizeLinkPath(" /ClassicMD:Universe1/steps "), "&/ClassicMD:Universe1/steps");
  assert.equal(normalizeLinkPath("&/Scene/cam.x"), "&/Scene/cam.x");
  assert.equal(normalizeLinkPath("/"), null);
  assert.equal(normalizeLinkPath("&/"), null);
  assert.equal(normalizeLinkPath("hello"), null);
  assert.equal(normalizeLinkPath(null), null);
});

test("resolveContextMenuEntries, nested groups, and registerContextMenu build layered context menus", () => {
  const ran = [];
  const doc = { activeElement: null, getSelection: () => ({ toString: () => "" }) };
  const view = { navigator: { userAgent: "Linux" } };
  doc.defaultView = view;

  const paramRow = {
    ownerDocument: doc,
    parentElement: null,
    closest: () => null,
  };
  const input = {
    tagName: "INPUT",
    type: "text",
    value: "42",
    selectionStart: 0,
    selectionEnd: 2,
    readOnly: false,
    disabled: false,
    ownerDocument: doc,
    parentElement: paramRow,
    closest: (selector) => (selector.includes("input") ? input : null),
  };

  const stopReg = registerContextMenu(paramRow, "param", () => ({
    exportPath: "/ClassicMD:Universe1/position",
    axisPath: "/ClassicMD:Universe1/position.x",
    commands: {
      copy_axis_path: { labelArgs: { axis: "x" }, run: () => ran.push("copy_axis") },
      copy_path: { showBind: false, run: () => ran.push("copy_path") },
      paste_link: { hidden: true, run: () => ran.push("paste_link") },
    },
  }));

  const contextMenus = {
    param: [
      { id: "copy-axis", kind: "command", command: "copy_axis_path", bind: "copy_path", label: "context.copy_axis_path", locale: "lattice-wgui.inspector" },
      { id: "copy", kind: "command", command: "copy_path", bind: "copy_path", label: "context.copy_path", locale: "lattice-wgui.inspector" },
      { id: "paste", kind: "command", command: "paste_link", bind: "paste_link", label: "context.paste_link", locale: "lattice-wgui.inspector" },
      { id: "sep", kind: "separator" },
      {
        id: "more",
        kind: "group",
        label: "More",
        submenu: true,
        items: [{ id: "toggle", kind: "toggle", export: 9, label: "Flag", bind: "toggle_flag" }],
      },
    ],
  };

  const built = buildContextMenu({ target: input, view }, { contextMenus, baseContext: { windowName: "main" } });
  // Editable items come first, separator, then param items (copy_axis, copy, More submenu; trailing separator stripped).
  assert.equal(built.context.exportPath, "/ClassicMD:Universe1/position");
  assert.equal(built.context.axisPath, "/ClassicMD:Universe1/position.x");
  assert.equal(built.items.some((item) => item.command === "cut"), true);
  assert.equal(built.items.some((item) => item.separator), true);
  const copyAxis = built.items.find((item) => item.command === "copy_axis_path");
  const copyFull = built.items.find((item) => item.command === "copy_path");
  const group = built.items.find((item) => item.kind === "group");
  assert.deepEqual(copyAxis.labelArgs, { axis: "x" });
  assert.equal(copyFull.showBind, false);
  assert.equal(group.submenu, true);
  assert.equal(group.items[0].bind, "toggle_flag");

  const foundCopy = findContextCommand(input, ["copy_axis_path", "copy_path"]);
  foundCopy.command.run();
  assert.deepEqual(ran, ["copy_axis"]);

  const resolvedEmptyGroup = resolveContextMenuEntries(
    [{ id: "g", kind: "group", label: "Empty", items: [{ id: "h", kind: "command", command: "paste_link", label: "Paste" }] }],
    { commands: { paste_link: { hidden: true, run: () => {} } } },
  );
  assert.deepEqual(resolvedEmptyGroup, []);

  stopReg();
});

test("resolveContextMenuEntries projects client-side choice commands and strips hidden trailing separators", () => {
  const chosen = [];
  const template = [
    { id: "popout", kind: "command", command: "popout", label: "panel.popout" },
    { id: "sep", kind: "separator" },
    { id: "style", kind: "command", command: "tabs_style", label: "tabs.style" },
  ];

  const expanded = resolveContextMenuEntries(template, {
    commands: {
      popout: { disabled: false, run: () => {} },
      tabs_style: {
        hidden: false,
        value: "standard",
        choices: [
          { value: "standard", label: "Standard" },
          { value: "icons", label: "Icons" },
        ],
        run: (next) => chosen.push(next),
      },
    },
  });
  assert.equal(expanded.length, 3);
  assert.equal(expanded[2].kind, "choice");
  assert.equal(expanded[2].currentValue, "standard");
  assert.deepEqual(expanded[2].choices, [
    { value: "standard", label: "Standard" },
    { value: "icons", label: "Icons" },
  ]);
  expanded[2].run("icons");
  assert.deepEqual(chosen, ["icons"]);

  const collapsed = resolveContextMenuEntries(template, {
    commands: {
      popout: { disabled: true, run: () => {} },
      tabs_style: { hidden: true, value: "standard", choices: [] },
    },
  });
  assert.equal(collapsed.length, 1);
  assert.equal(collapsed[0].command, "popout");
  assert.equal(collapsed[0].disabled, true);
});
