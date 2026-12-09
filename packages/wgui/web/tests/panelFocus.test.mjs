import assert from "node:assert/strict";
import { test } from "node:test";
import {
  focusWindowHeader, headerDirectionAction, headerNavigationAction, moveFocusWithin, pickCyclicTarget,
  pickDirectionalTarget, resolveHistoryStack, stepWindowHeader, windowHeaderTarget,
} from "../src/panelFocus.js";

function rect(left, top, width, height) {
  return { left, top, right: left + width, bottom: top + height, width, height };
}

test("pickDirectionalTarget chooses nearest aligned group or scene across directions", () => {
  const targets = [
    { id: "tree", rect: rect(0, 0, 260, 400) },
    { id: "inspector", rect: rect(0, 400, 260, 400) },
    { id: "scene", rect: rect(260, 0, 740, 620) },
    { id: "activity", rect: rect(260, 620, 740, 180) },
  ];

  assert.equal(pickDirectionalTarget(targets, "tree", "down")?.id, "inspector");
  assert.equal(pickDirectionalTarget(targets, "inspector", "up")?.id, "tree");
  assert.equal(pickDirectionalTarget(targets, "tree", "right")?.id, "scene");
  assert.equal(pickDirectionalTarget(targets, "inspector", "right")?.id, "scene");
  assert.equal(pickDirectionalTarget(targets, "scene", "down")?.id, "activity");
  assert.equal(pickDirectionalTarget(targets, "activity", "up")?.id, "scene");
  assert.equal(pickDirectionalTarget(targets, "scene", "left")?.id, "tree");
  assert.equal(pickDirectionalTarget(targets, "activity", "left")?.id, "inspector");
  assert.equal(pickDirectionalTarget(targets, "tree", "left"), null);
  assert.equal(pickDirectionalTarget(targets, "scene", "right"), null);
});

test("pickDirectionalTarget prefers overlapping neighbors over diagonal ones", () => {
  const targets = [
    { id: "leftTop", rect: rect(0, 0, 200, 300) },
    { id: "leftBottom", rect: rect(0, 300, 200, 300) },
    { id: "center", rect: rect(200, 150, 400, 300) },
  ];
  assert.equal(pickDirectionalTarget(targets, "leftBottom", "right")?.id, "center");
  assert.equal(pickDirectionalTarget(targets, "leftTop", "right")?.id, "center");
});

test("pickCyclicTarget walks targets in reading order forward and backward", () => {
  const targets = [
    { id: "activity", rect: rect(260, 620, 740, 180) },
    { id: "scene", rect: rect(260, 0, 740, 620) },
    { id: "inspector", rect: rect(0, 400, 260, 400) },
    { id: "tree", rect: rect(0, 0, 260, 400) },
  ];

  assert.equal(pickCyclicTarget(targets, null, 1)?.id, "tree");
  assert.equal(pickCyclicTarget(targets, null, -1)?.id, "activity");
  assert.equal(pickCyclicTarget(targets, "tree", 1)?.id, "scene");
  assert.equal(pickCyclicTarget(targets, "scene", 1)?.id, "inspector");
  assert.equal(pickCyclicTarget(targets, "inspector", 1)?.id, "activity");
  assert.equal(pickCyclicTarget(targets, "activity", 1)?.id, "tree");
  assert.equal(pickCyclicTarget(targets, "tree", -1)?.id, "activity");
});

test("headerNavigationAction maps strip edges and inward arrow across all four sides", () => {
  assert.equal(headerNavigationAction("top", "ArrowLeft"), "prev");
  assert.equal(headerNavigationAction("top", "ArrowRight"), "next");
  assert.equal(headerNavigationAction("top", "ArrowDown"), "enter");
  assert.equal(headerNavigationAction("top", "ArrowUp"), null);

  assert.equal(headerNavigationAction("bottom", "ArrowLeft"), "prev");
  assert.equal(headerNavigationAction("bottom", "ArrowRight"), "next");
  assert.equal(headerNavigationAction("bottom", "ArrowUp"), "enter");
  assert.equal(headerNavigationAction("bottom", "ArrowDown"), null);

  assert.equal(headerNavigationAction("left", "ArrowUp"), "prev");
  assert.equal(headerNavigationAction("left", "ArrowDown"), "next");
  assert.equal(headerNavigationAction("left", "ArrowRight"), "enter");
  assert.equal(headerNavigationAction("left", "ArrowLeft"), null);

  assert.equal(headerNavigationAction("right", "ArrowUp"), "prev");
  assert.equal(headerNavigationAction("right", "ArrowDown"), "next");
  assert.equal(headerNavigationAction("right", "ArrowLeft"), "enter");
  assert.equal(headerNavigationAction("right", "ArrowRight"), null);

  assert.equal(headerNavigationAction("left", "Home"), "first");
  assert.equal(headerNavigationAction("top", "End"), "last");
  assert.equal(headerDirectionAction("top", "down"), "enter");
  assert.equal(headerDirectionAction("left", "down"), "next");
  assert.equal(headerDirectionAction("left", "up"), "prev");
});

test("pickDirectionalTarget moves between panel headers and content targets seamlessly", () => {
  const targets = [
    { id: "tree:header", kind: "header", rect: rect(0, 0, 260, 30) },
    { id: "tree:content", kind: "group", rect: rect(0, 30, 260, 370) },
    { id: "inspector:header", kind: "header", rect: rect(0, 400, 260, 30) },
    { id: "inspector:content", kind: "group", rect: rect(0, 430, 260, 370) },
    { id: "scene", kind: "scene", rect: rect(260, 0, 740, 800) },
  ];

  assert.equal(pickDirectionalTarget(targets, "tree:content", "up")?.id, "tree:header");
  assert.equal(pickDirectionalTarget(targets, "tree:header", "down")?.id, "tree:content");
  assert.equal(pickDirectionalTarget(targets, "tree:content", "down")?.id, "inspector:header");
  assert.equal(pickDirectionalTarget(targets, "inspector:header", "up")?.id, "tree:content");
  assert.equal(pickDirectionalTarget(targets, "inspector:header", "down")?.id, "inspector:content");
  assert.equal(pickDirectionalTarget(targets, "tree:header", "right")?.id, "scene");
});

test("window header includes unavailable actions, skips popup items and returns below the active control", () => {
  const doc = { activeElement: null };
  const item = (x, width, { popup = false, disabled = false, unavailable = false } = {}) => {
    const el = {
      tabIndex: 0,
      isConnected: true,
      offsetParent: {},
      disabled,
      checkVisibility: () => true,
      closest: (selector) => popup || (unavailable && selector.includes('[aria-disabled="true"]')) ? el : null,
      contains: (active) => active === el,
      focus: () => { doc.activeElement = el; },
      getBoundingClientRect: () => rect(x, 0, width, 28),
    };
    return el;
  };
  const menu = item(0, 100);
  const popupItem = item(140, 50, { popup: true });
  const search = item(350, 300);
  const disabled = item(700, 100, { disabled: true });
  const undo = item(825, 40, { unavailable: true });
  const close = item(960, 40);
  const controls = [menu, popupItem, search, disabled, undo, close];
  const bar = {
    ownerDocument: doc,
    querySelectorAll: () => controls,
    contains: (el) => controls.includes(el),
    getBoundingClientRect: () => rect(0, 0, 1000, 28),
  };
  const tree = { id: "tree:header", kind: "header", rect: rect(0, 28, 260, 28) };
  const scene = { id: "scene", kind: "scene", rect: rect(260, 28, 740, 772) };

  const header = windowHeaderTarget(bar);
  const entry = pickDirectionalTarget([tree, scene, header], tree.id, "up");
  assert.equal(entry, header);
  focusWindowHeader(entry, tree.rect);
  assert.equal(doc.activeElement, menu);
  assert.equal(pickDirectionalTarget([tree, scene, windowHeaderTarget(bar)], header.id, "down"), tree);
  assert.equal(stepWindowHeader(windowHeaderTarget(bar), "right"), true);
  assert.equal(doc.activeElement, search);
  assert.equal(pickDirectionalTarget([tree, scene, windowHeaderTarget(bar)], header.id, "down"), scene);
  assert.equal(stepWindowHeader(windowHeaderTarget(bar), "right"), true);
  assert.equal(doc.activeElement, undo);
  assert.equal(stepWindowHeader(windowHeaderTarget(bar), "right"), true);
  assert.equal(doc.activeElement, close);
  assert.equal(stepWindowHeader(windowHeaderTarget(bar), "right"), false);
  popupItem.focus();
  assert.equal(stepWindowHeader(windowHeaderTarget(bar), "right"), false);
});

test("moveFocusWithin moves focus across 2D logical controls inside a container", () => {
  const focused = [];
  const item = (name, x, y, w = 80, h = 24) => {
    const el = {
      name,
      isConnected: true,
      offsetParent: {},
      disabled: false,
      getBoundingClientRect: () => rect(x, y, w, h),
      focus: () => focused.push(el),
      scrollIntoView: () => {},
    };
    return el;
  };
  const chipA = item("chipA", 100, 120);
  const chipB = item("chipB", 190, 120);
  const branch = item("branch", 100, 170, 120, 22);
  const items = [chipA, chipB, branch];
  const container = {
    contains: (el) => items.includes(el),
    querySelectorAll: () => items,
  };

  assert.equal(moveFocusWithin(container, chipA, "right"), true);
  assert.equal(focused.at(-1), chipB);
  assert.equal(moveFocusWithin(container, chipB, "left"), true);
  assert.equal(focused.at(-1), chipA);
  assert.equal(moveFocusWithin(container, chipA, "down"), true);
  assert.equal(focused.at(-1), branch);
  assert.equal(moveFocusWithin(container, branch, "up"), true);
  assert.equal(focused.at(-1), chipA);
  assert.equal(moveFocusWithin(container, branch, "down"), false);
});

test("pickDirectionalTarget uses recency, skips headers, and defaults to top-most stacked panel", () => {
  const targets = [
    { id: "tree:header", kind: "header", rect: rect(0, 0, 260, 30) },
    { id: "tree:content", kind: "group", rect: rect(0, 30, 260, 290) },
    { id: "inspector:header", kind: "header", rect: rect(0, 320, 260, 30) },
    { id: "inspector:content", kind: "group", rect: rect(0, 350, 260, 450) },
    { id: "scene", kind: "scene", rect: rect(260, 0, 740, 800) },
  ];

  assert.equal(pickDirectionalTarget(targets, "scene", "left")?.id, "tree:content");

  const inspectorRecent = new Map([
    ["tree:content", 1],
    ["inspector:content", 5],
  ]);
  assert.equal(pickDirectionalTarget(targets, "scene", "left", { recency: inspectorRecent })?.id, "inspector:content");

  const treeRecent = new Map([
    ["tree:content", 6],
    ["inspector:content", 5],
  ]);
  assert.equal(pickDirectionalTarget(targets, "scene", "left", { recency: treeRecent })?.id, "tree:content");

  const grazingTargets = [
    { id: "bottomLeft", kind: "group", rect: rect(0, 300, 260, 300) },
    { id: "topRight", kind: "group", rect: rect(260, 0, 400, 310) },
    { id: "bottomRight", kind: "group", rect: rect(260, 310, 400, 290) },
  ];
  assert.equal(pickDirectionalTarget(grazingTargets, "bottomLeft", "right")?.id, "bottomRight");
});

test("resolveHistoryStack maps focused areas to default, scene, layout, and preserves active stack in bars", () => {
  const makeNode = (tokens, dataset = {}, parent = null) => {
    const matchOne = (selector) => {
      if (selector.includes(".")) {
        return selector.split(",").some((part) => {
          const classes = part.trim().split(/\s+/).filter(Boolean);
          if (classes.length === 1) return tokens.includes(classes[0]);
          if (classes.length === 2) return tokens.includes(classes[1]) && parent?.closest?.(classes[0]);
          return false;
        });
      }
      const attr = selector.trim();
      return attr.startsWith("[") && tokens.includes(attr);
    };
    const el = {
      dataset,
      closest: (selector) => {
        if (matchOne(selector)) return el;
        return parent?.closest?.(selector) ?? null;
      },
    };
    return el;
  };

  const registeredPanels = {
    inspector: { kind: "inspector" },
    scene: { kind: "scene", historyStack: "scene" },
  };

  const inspectorPanel = makeNode([".wgui-panel"], { wguiPanel: "inspector" });
  const inspectorInput = makeNode([], {}, inspectorPanel);
  assert.equal(resolveHistoryStack(inspectorInput, registeredPanels), "default");

  const floatingInspector = makeNode([".floating-panel"], { wguiPanel: "inspector" });
  assert.equal(resolveHistoryStack(floatingInspector, registeredPanels), "default");

  const scenePanel = makeNode([".wgui-panel"], { wguiPanel: "scene" });
  const sceneCanvas = makeNode([], {}, scenePanel);
  assert.equal(resolveHistoryStack(sceneCanvas, registeredPanels), "scene");

  const background = makeNode([".background-layer"]);
  const bgScene = makeNode([".scene"], {}, background);
  assert.equal(resolveHistoryStack(bgScene, registeredPanels), "scene");

  assert.equal(resolveHistoryStack(makeNode([".area-sash"]), registeredPanels), "layout");
  assert.equal(resolveHistoryStack(makeNode([".area-corner"]), registeredPanels), "layout");
  assert.equal(resolveHistoryStack(makeNode([".dv-tabs-and-actions-container"]), registeredPanels), "layout");
  assert.equal(resolveHistoryStack(makeNode([".stage"]), registeredPanels), "layout");

  const titlebar = makeNode([".titlebar"]);
  const undoBtn = makeNode(["[data-wgui-titlebar-item]"], {}, titlebar);
  assert.equal(resolveHistoryStack(undoBtn, registeredPanels), null);
  assert.equal(resolveHistoryStack(makeNode([".titlebar-menu-list"]), registeredPanels), null);
  assert.equal(resolveHistoryStack(makeNode([".wgui-context-menu"]), registeredPanels), null);
});
