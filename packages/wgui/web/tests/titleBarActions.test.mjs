import assert from "node:assert/strict";
import { test } from "node:test";
import { actionAvailable, combineWindowTitleBar, resolveActionArgs, resolveTitleBar } from "../src/titleBarActions.js";

test("resolveActionArgs substitutes header and selection placeholders while keeping literals", () => {
  const context = {
    windowName: "main",
    groupName: "activity",
    panelName: "terminal-2",
    panelKind: "terminal",
    selected: 42,
    selectedPath: "/ClassicMD/Universe1",
  };
  assert.deepEqual(resolveActionArgs(["$selectedPath", "activity", "$window"], context), [
    "/ClassicMD/Universe1",
    "activity",
    "main",
  ]);
  assert.deepEqual(resolveActionArgs(["$panel", "$kind", "$group", "$selected", 7, true], context), [
    "terminal-2",
    "terminal",
    "activity",
    42,
    7,
    true,
  ]);
  assert.deepEqual(resolveActionArgs(undefined, context), []);
  assert.deepEqual(resolveActionArgs(["$selectedPath"], {}), [""]);
});

test("actionAvailable respects undefined, booleans, and positive counts", () => {
  assert.equal(actionAvailable(undefined, null), true);
  assert.equal(actionAvailable(null, null), false);
  assert.equal(actionAvailable(10, false), false);
  assert.equal(actionAvailable(10, true), true);
  assert.equal(actionAvailable(10, 0), false);
  assert.equal(actionAvailable(10, 2), true);
});

test("resolveTitleBar resolves zoned widgets and legacy flat bars", () => {
  const widgetView = { template: "<div />" };
  const resolvedZoned = resolveTitleBar(
    {
      zones: {
        left: [{ id: 1, kind: "category", label: "menu.file" }],
        center: [
          { id: 2, kind: "action", label: "undo" },
          { id: 3, kind: "widget" },
          { id: 99, kind: "widget" },
        ],
        right: [{ id: 4, kind: "action", label: "window.close", tone: "danger" }],
      },
    },
    { 3: { kind: "tree-search", packageName: "Lattice-wgui", view: widgetView } },
  );
  assert.equal(resolvedZoned.hasItems, true);
  assert.equal(resolvedZoned.zones.left.length, 1);
  assert.equal(resolvedZoned.zones.center.length, 2);
  assert.deepEqual(resolvedZoned.zones.center[1], {
    id: 3,
    kind: "widget",
    widgetKind: "tree-search",
    packageName: "Lattice-wgui",
    view: widgetView,
  });
  assert.equal(resolvedZoned.zones.right[0].tone, "danger");

  const legacy = resolveTitleBar(
    {
      categories: [{ id: 10, label: "menu.view" }],
      actions: [{ id: 11, kind: "action", label: "undo" }],
      widgets: [{ id: 3 }],
    },
    { 3: { kind: "tree-search", packageName: "Lattice-wgui", view: widgetView } },
  );
  assert.equal(legacy.zones.left[0].kind, "category");
  assert.equal(legacy.zones.center.length, 2);
  assert.equal(legacy.zones.right.length, 0);
  assert.equal(resolveTitleBar(null, {}), null);
});

test("combineWindowTitleBar merges default window bar zones with own window bar", () => {
  const own = {
    zones: {
      left: [{ id: "file" }],
      center: [{ id: "undo" }],
      right: [],
    },
  };
  const defaults = {
    zones: {
      left: [{ id: "mac-close" }],
      center: [{ id: "status" }],
      right: [{ id: "close" }],
    },
  };
  const merged = combineWindowTitleBar(own, defaults, true);
  assert.deepEqual(merged.zones.left, [{ id: "mac-close" }, { id: "file" }]);
  assert.deepEqual(merged.zones.center, [{ id: "undo" }, { id: "status" }]);
  assert.deepEqual(merged.zones.right, [{ id: "close" }]);

  const offline = combineWindowTitleBar(own, defaults, false);
  assert.deepEqual(offline.zones.left, [{ id: "file" }]);
  assert.deepEqual(offline.zones.center, [{ id: "undo" }]);
  assert.deepEqual(offline.zones.right, []);
  assert.equal(combineWindowTitleBar(null, defaults, false), null);
});
