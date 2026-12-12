import type { ComputedRef, ShallowRef } from "vue";
import { boxesOverlap, defaultEdge, sideBox } from "../../packages/panes/src/index.ts";
import { cssLength } from "../cssLength.js";
import { computeDockMembership, countLayoutChanges } from "./layoutMath.ts";
import { panelCatalog, type LayoutStateSlice, type SavedWindowEntry, type ShellGroup, type StageBinding } from "./types.ts";
import { addPanelAction, arrangeWorkspaceAction, foldBoundaryAction, toggleFoldAction } from "./workspaceActions.ts";

const StripVariable = "--wgui-tabs-height";
const SaveDelayMs = 400;

export interface LayoutPersistDeps {
  mainWindow: string;
  state: Readonly<ShallowRef<LayoutStateSlice>>;
  layoutSignature: ComputedRef<string>;
  groups: Map<string, ShellGroup>;
  groupEls: Map<string, HTMLElement>;
  defaultGroup: (kind: string) => string;
  allocPanelId: (kind: string) => string;
  allStages: () => Array<[string, StageBinding]>;
  stageElementForWindow: (name: string) => HTMLElement | null;
  viewForWindowName: (name: string) => Window | null;
  dimensions: (name: string, saved?: SavedWindowEntry) => { width: number; height: number };
  movingDivider: () => boolean;
  isArranging: () => boolean;
  getAppliedLayout: () => string;
  getAppliedEdits: () => number;
  applySelectedLayout: () => Promise<void>;
  applyTreeEdits: () => Promise<void>;
}

export function createLayoutPersist(deps: LayoutPersistDeps) {
  let saveTimer = 0;
  const clearSaveTimer = () => clearTimeout(saveTimer);
  const scheduleSaveTimer = (writeBounds = true) => {
    saveTimer = window.setTimeout(() => void saveLayout(writeBounds), SaveDelayMs);
  };

  async function openInitialPanels(): Promise<Array<{ name: string; kind: string; group: string }>> {
    const opened: Array<{ name: string; kind: string; group: string }> = [];
    for (const { kind, underlay } of Object.values(panelCatalog)) {
      if (underlay) continue;
      const panel = { name: deps.allocPanelId(kind), kind, group: deps.defaultGroup(kind) };
      await addPanelAction(panel.name, panel.kind, panel.group, deps.mainWindow);
      opened.push(panel);
    }
    return opened;
  }

  function arrangeTree(
    placements: Map<string, Map<string, string[]>>,
    active: Map<string, string>,
    geometry: Map<string, Record<string, unknown>> = new Map(),
    layoutChanges?: number,
    foldMetrics?: unknown[],
  ): Promise<void> {
    const windows = [...placements].map(([name, winGroups]) => ({
      name,
      groups: [...winGroups].map(([groupName, groupPanels]) => {
        const entry: Record<string, unknown> = {
          name: groupName,
          panels: groupPanels,
          active: active.get(groupName) ?? groupPanels[0] ?? "",
        };
        const geom = geometry.get(groupName);
        if (geom) entry.geometry = geom;
        return entry;
      }),
    }));
    const spec: Record<string, unknown> = {
      windows,
      layoutEdits: deps.getAppliedEdits(),
      layoutRevision: deps.state.value.layout?.revision ?? 0,
    };
    if (layoutChanges !== undefined) spec.layoutChanges = layoutChanges;
    if (foldMetrics !== undefined) spec.foldMetrics = foldMetrics;
    return arrangeWorkspaceAction(spec);
  }

  async function requestFold(op: "foldBoundary" | "toggleFold", fields: Record<string, unknown>): Promise<unknown> {
    const layoutEdits = deps.getAppliedEdits();
    const layoutRevision = deps.state.value.layout?.revision ?? 0;
    try {
      if (op === "toggleFold") {
        return await toggleFoldAction(String(fields.group ?? ""), String(fields.side ?? ""), layoutEdits, layoutRevision);
      }
      return await foldBoundaryAction({ ...fields, layoutEdits, layoutRevision });
    } catch (failure: unknown) {
      console.warn("workspace group could not be folded", (failure as { message?: string })?.message);
      return false;
    }
  }

  function updateAreas(): void {
    const savedByName = new Map(deps.state.value.groups.map((group) => [group.name, group]));
    for (const [windowName, stage] of deps.allStages()) {
      const el = deps.stageElementForWindow(windowName);
      if (!el?.clientWidth || !el.clientHeight) continue;
      const activeInWindow = stage.snapshot.value.areas.filter((area) => area.group !== null);
      const rectangles: Array<Record<string, unknown>> = [];
      for (const area of activeInWindow) {
        const saved = area.group ? savedByName.get(area.group) : undefined;
        const box = saved && saved.window === windowName && sideBox(saved as never, el.clientWidth, el.clientHeight);
        if (box && !rectangles.some((other) => boxesOverlap(box, other as never))) {
          const model = area.group ? deps.groups.get(area.group) : undefined;
          if (model) {
            if (saved.tabs) model.tabs = saved.tabs;
            if (saved.edge) model.edge = saved.edge;
          }
          rectangles.push({ ...saved, ...box, id: area.group });
        }
      }
      if (rectangles.length === activeInWindow.length) {
        stage.controller.adopt(rectangles as never, {
          size: { width: el.clientWidth, height: el.clientHeight },
          inferLinks: false,
          animateFolds: true,
          view: deps.viewForWindowName(windowName) ?? undefined,
        });
      }
    }
  }

  async function saveLayout(writeBounds = true): Promise<void> {
    if (deps.movingDivider() || deps.getAppliedEdits() !== deps.state.value.layoutEdits) return;
    const signature = deps.layoutSignature.value;
    const geometry = new Map<string, Record<string, unknown>>();
    const remember = ({ id, collapsed, ...bounds }: { id: string; collapsed?: unknown; [k: string]: unknown }) => {
      const group = deps.groups.get(id);
      if (!group) return;
      const { tabs = "standard", edge = defaultEdge(tabs) } = group;
      geometry.set(id, { ...bounds, tabs, edge, collapsed: collapsed ?? {} });
    };
    try {
      const membership = computeDockMembership(deps.mainWindow, deps.state.value, deps.groups, deps.defaultGroup);
      const all = deps.allStages();
      for (const [, stage] of all) {
        for (const area of stage.controller.geometry()) remember(area as never);
      }
      const foldMetrics = all.map(([name, stage]) =>
        stage.controller.measureFoldMetrics(name, deps.groupEls, StripVariable, (el: Element, variable: string) => cssLength(el, variable)),
      );
      await arrangeTree(
        membership.placements,
        membership.active,
        writeBounds ? geometry : new Map(),
        countLayoutChanges(deps.state.value, membership.placements, geometry, deps.dimensions),
        foldMetrics,
      );
      if (deps.isArranging() || signature !== deps.layoutSignature.value || deps.getAppliedEdits() !== deps.state.value.layoutEdits) return;
    } catch (failure: unknown) {
      if ((failure as { code?: string })?.code !== "StaleLayout") {
        console.warn("workspace layout was not saved", (failure as { message?: string })?.message);
      }
    }
  }

  function scheduleSave({ immediate = false } = {}): void {
    if (deps.isArranging() || deps.movingDivider()) return;
    if (deps.getAppliedLayout() !== deps.layoutSignature.value) {
      void deps.applySelectedLayout();
      return;
    }
    if (deps.getAppliedEdits() !== deps.state.value.layoutEdits) {
      void deps.applyTreeEdits();
      return;
    }
    clearSaveTimer();
    if (immediate) void saveLayout();
    else scheduleSaveTimer(true);
  }

  return {
    clearSaveTimer, scheduleSaveTimer, openInitialPanels, arrangeTree,
    requestFold, updateAreas, saveLayout, scheduleSave,
  };
}
