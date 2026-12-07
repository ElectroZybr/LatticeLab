import assert from "node:assert/strict";
import { test } from "node:test";
import { actionAvailable, collectBarWidgets, combineWindowTitleBar, resolveActionArgs, resolveTitleBar } from "../src/titleBarActions.js";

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
  assert.deepEqual(
    resolveActionArgs(["$exportPath", "$axisPath", "$exportId", "$exportName", "$nodePath", "$nodeId"], {
      exportPath: "/Scene/cam",
      axisPath: "/Scene/cam.x",
      exportId: 12,
      exportName: "cam",
      nodePath: "/Scene",
      nodeId: 3,
    }),
    ["/Scene/cam", "/Scene/cam.x", 12, "cam", "/Scene", 3],
  );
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

test("resolveTitleBar and collectBarWidgets handle zoned bars", () => {
  const widgetView = { template: "<div />" };
  const raw = {
    zones: {
      left: [{ id: 1, kind: "category", label: "menu.file" }],
      center: [
        { id: 2, kind: "action", label: "undo" },
        { id: 3, kind: "widget", implementation: "Lattice-wgui::TreeSearch", web: "packages/lattice-wgui/web", widgetKind: "tree-search" },
        { id: 99, kind: "widget", implementation: "Missing::Widget", web: "packages/missing/web", widgetKind: "missing" },
      ],
      right: [{ id: 4, kind: "action", label: "window.close", tone: "danger" }],
    },
  };
  const resolvedZoned = resolveTitleBar(raw, { 3: { kind: "tree-search", packageName: "Lattice-wgui", view: widgetView } });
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
  assert.deepEqual(collectBarWidgets(raw), [
    { id: 3, implementation: "Lattice-wgui::TreeSearch", web: "packages/lattice-wgui/web", kind: "tree-search" },
    { id: 99, implementation: "Missing::Widget", web: "packages/missing/web", kind: "missing" },
  ]);
  assert.equal(resolveTitleBar(null, {}), null);
  assert.equal(resolveTitleBar({}, {}), null);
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
