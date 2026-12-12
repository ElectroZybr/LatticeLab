import {
  areaSides,
  defaultEdge,
  fillGroupBoxes,
  inferAreaLinks,
  layoutWindows,
  presetBoxes,
  updateAreaLinks,
} from "../../packages/panes/src/index.ts";
import { panelCatalog, type LayoutStateSlice, type SavedWindowEntry, type ShellGroup } from "./types.ts";

export function computeDockMembership(
  mainWindow: string,
  state: LayoutStateSlice,
  groups: Map<string, ShellGroup>,
  defaultGroup: (kind: string) => string,
) {
  const placements = new Map<string, Map<string, string[]>>([[mainWindow, new Map()]]);
  if (state.layout) layoutWindows(state.layout as never, [], placements);
  const active = new Map<string, string>();
  const placed = new Set<string>();
  for (const group of groups.values()) {
    if (!group.panels.length) continue;
    for (const winGroups of placements.values()) winGroups.delete(group.id);
    if (!placements.has(group.window)) placements.set(group.window, new Map());
    placements.get(group.window)!.set(group.id, [...group.panels]);
    active.set(group.id, group.activePanel ?? group.panels[0]!);
    for (const panelId of group.panels) placed.add(panelId);
  }
  for (const panel of state.panels) {
    if (!placed.has(panel.name) && !panelCatalog[panel.kind]) {
      const group = panel.group ?? defaultGroup(panel.kind);
      const winGroups = [...placements.values()].find((entry) => entry.has(group)) ?? placements.get(mainWindow);
      winGroups?.set(group, [...(winGroups.get(group) ?? []), panel.name]);
    }
  }
  return { placements, active };
}

export function countLayoutChanges(
  state: LayoutStateSlice,
  placements: Map<string, Map<string, string[]>>,
  geometry: Map<string, Record<string, unknown>>,
  dimensions: (name: string, saved?: SavedWindowEntry) => { width: number; height: number },
): number {
  const { layout, windows } = state;
  if (!layout) return 0;
  const expected = new Map<string, Record<string, unknown>>();
  const open = [...geometry.keys()].map((group) => ({ name: group, group }));
  for (const preset of layoutWindows(layout as never, open)) {
    const { name } = preset;
    const { width, height } = dimensions(name, windows.find((w) => w.name === name));
    if (!width || !height) continue;
    const boxes = presetBoxes(preset, width, height).map((box) => ({ ...box, group: box.id, name: box.id }));
    const linked = preset.rects
      ? updateAreaLinks(boxes as never, boxes as never, false)
      : inferAreaLinks(boxes as never, { width, height });
    for (const box of linked as unknown as Array<Record<string, unknown>>) {
      const tabs = (box.tabs as string | undefined) ?? "standard";
      const edge = (box.edge as string | undefined) ?? defaultEdge(tabs);
      expected.set(String(box.name), {
        name, ...areaSides(box as never), scale: { left: width, right: width, top: height, bottom: height },
        tabs, edge, collapsed: box.collapsed, links: box.links,
      });
    }
  }
  const equalFold = (a: Record<string, unknown> = {}, b: Record<string, unknown> = {}) => {
    const aBefore = a.before as Record<string, unknown> | undefined;
    const bBefore = b.before as Record<string, unknown> | undefined;
    return a.axis === b.axis && a.letter === b.letter && a.size === b.size &&
      a.trailing === b.trailing && aBefore?.tabs === bBefore?.tabs && aBefore?.edge === bBefore?.edge;
  };
  let count = 0;
  for (const [windowName, winGroups] of placements) {
    for (const groupName of winGroups.keys()) {
      const current = geometry.get(groupName);
      if (!current) continue;
      const target = expected.get(groupName);
      const scale = target?.scale as Record<string, number> | undefined;
      const tLinks = target?.links as Record<string, string> | undefined;
      const cLinks = current.links as Record<string, string> | undefined;
      if (!target || target.name !== windowName || target.tabs !== current.tabs || target.edge !== current.edge ||
        !equalFold(target.collapsed as Record<string, unknown>, current.collapsed as Record<string, unknown>) ||
        (scale && Object.keys(scale).some((side) =>
          Math.abs((current[side] as number) * scale[side]! - (target[side] as number)) > 2 || cLinks?.[side] !== tLinks?.[side]))) {
        ++count;
      }
    }
  }
  return count;
}

export function buildRestoredWindows(
  mainWindow: string,
  emptyLayout: Record<string, unknown>,
  state: LayoutStateSlice,
  defaultGroup: (kind: string) => string,
  dimensions: (name: string, saved?: SavedWindowEntry) => { width: number; height: number },
) {
  const { windows, panels: savedPanels, groups: savedGroups } = state;
  const live = savedPanels.filter(({ kind }) => Boolean(panelCatalog[kind]));
  const suggested = layoutWindows((state.layout ?? emptyLayout) as never, live);
  const members = new Map<string, string[]>();
  for (const { name, kind, group = defaultGroup(kind) } of live) {
    const list = members.get(group) ?? [];
    list.push(name);
    members.set(group, list);
  }
  const restored: Array<Record<string, unknown>> = [];
  for (const saved of windows) {
    const { name } = saved;
    const preset = suggested.find((w) => w.name === name);
    const { width, height } = dimensions(name, saved);
    const occupied = savedGroups
      .filter((group) => name === group.window && members.has(group.name))
      .map((group) => ({ ...group, id: group.name, views: members.get(group.name) }));
    if (name !== mainWindow && !occupied.length) continue;
    const suggestions = presetBoxes(preset, width, height);
    const rectangles = fillGroupBoxes(occupied as never, suggestions, width, height);
    restored.push({ name, ...(name !== mainWindow ? { monitor: preset?.monitor } : {}), rectangles, inferLinks: false });
  }
  if (!restored.some(({ name }) => name === mainWindow)) restored.push({ name: mainWindow, rectangles: [], inferLinks: false });
  return { restored, live, activeSet: new Set<string | null | undefined>(savedGroups.map(({ active }) => active)) };
}

export function computeLayoutPlan(
  mainWindow: string,
  emptyLayout: Record<string, unknown>,
  state: LayoutStateSlice,
  groups: Map<string, ShellGroup>,
  openPanels: Map<string, { id: string; kind: string; group: string }>,
  defaultGroup: (kind: string) => string,
  opened: Array<{ name: string; kind: string; group: string }>,
) {
  const live = new Map(state.panels.map(({ name, kind, group }) => [name, { name, kind, group: group ?? defaultGroup(kind) }]));
  for (const panel of opened) live.set(panel.name, panel);
  for (const panel of openPanels.values()) {
    if (!live.has(panel.id)) live.set(panel.id, { name: panel.id, kind: panel.kind, group: panel.group });
  }
  const available = [...live.values()].filter(({ kind }) => Boolean(panelCatalog[kind]));
  const placements = new Map<string, Map<string, string[]>>();
  const styles = new Map<string, { tabs?: string; edge?: string; collapsed?: Record<string, unknown> }>();
  const visibleWindows = layoutWindows((state.layout ?? emptyLayout) as never, available, placements, styles as never);
  for (const { name, group, kind } of live.values()) {
    if (!panelCatalog[kind]) {
      const owner = [...placements.values()].find((winGroups) => winGroups.has(group)) ?? placements.get(mainWindow);
      owner?.set(group, [...(owner.get(group) ?? []), name]);
    }
  }
  const active = new Set<string | null | undefined>([...[...groups.values()].map((g) => g.activePanel), ...state.groups.map(({ active: a }) => a)]);
  const activeByGroup = new Map<string, string>();
  const emptyGeometry = new Map<string, Record<string, unknown>>();
  const fixed = new Map((state.layout?.windows ?? []).flatMap((w) => (w.rects ?? []).map((record) => [record.group, record as Record<string, unknown>])));
  for (const [, winGroups] of placements) {
    for (const [groupName, views] of winGroups) {
      const remembered = views.find((view) => active.has(view));
      if (remembered) activeByGroup.set(groupName, remembered);
      const { tabs = "standard", edge = defaultEdge(tabs), collapsed } = styles.get(groupName) ?? {};
      const { left = 0, top = 0, right = 0, bottom = 0, links = {} } = fixed.get(groupName) ?? {};
      emptyGeometry.set(groupName, { left, top, right, bottom, links, tabs, edge, collapsed: collapsed ?? {} });
    }
  }
  return { placements, activeByGroup, emptyGeometry, visibleWindows: visibleWindows as unknown as Array<Record<string, unknown>>, available, active };
}
