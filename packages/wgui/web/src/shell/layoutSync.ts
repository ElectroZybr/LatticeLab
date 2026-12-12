import { watch, type ComputedRef, type Ref, type ShallowRef } from "vue";
import { defaultEdge, presetBoxes } from "../../packages/panes/src/index.ts";
import { buildRestoredWindows, computeLayoutPlan } from "./layoutMath.ts";
import { nativeWindowGeometry, panelCatalog, type LayoutStateSlice, type SavedWindowEntry, type ShellGroup, type ShellPanel, type StageBinding } from "./types.ts";

const SaveDelayMs = 400;

export interface LayoutSyncDeps {
  mainWindow: string;
  state: Readonly<ShallowRef<LayoutStateSlice>>;
  layoutSignature: ComputedRef<string>;
  ready: Ref<boolean>;
  isComposed: () => boolean;
  groups: Map<string, ShellGroup>;
  openPanels: Map<string, ShellPanel>;
  activeGroupId: Ref<string | null>;
  previewFolds: Map<string, Record<string, unknown>>;
  gaps: Map<string, number>;
  mainStage: StageBinding;
  defaultGroup: (kind: string) => string;
  firstGroupIn: (windowName: string) => ShellGroup | null;
  bumpNextId: (value: number) => void;
  placePanelInModel: (name: string, kind: string, groupId: string, windowName: string) => void;
  closePanel: (panelId: string) => void;
  dimensions: (name: string, saved?: SavedWindowEntry) => { width: number; height: number };
  movingDivider: () => boolean;
  openSecondaryWindow: (name: string, opts: Record<string, unknown>) => Promise<unknown>;
  closeLayoutPopouts: () => Promise<void>;
  openRequestedWindows: () => void;
  openInitialPanels: () => Promise<Array<{ name: string; kind: string; group: string }>>;
  arrangeTree: (placements: Map<string, Map<string, string[]>>, active: Map<string, string>, geometry?: Map<string, Record<string, unknown>>) => Promise<void>;
  updateAreas: () => void;
  saveLayout: (writeBounds?: boolean) => Promise<void>;
  clearSaveTimer: () => void;
  scheduleSaveTimer: (writeBounds?: boolean) => void;
}

export function createLayoutSync(deps: LayoutSyncDeps) {
  const EmptyLayout = { windows: [{ name: deps.mainWindow, root: { background: true, weight: 1 } }] };
  let arranging = false;
  let closingFromTree = false;
  let appliedLayout = "";
  let appliedEdits = 0;

  async function renderWindows(
    windows: Array<Record<string, unknown>>,
    live: Array<{ name: string; kind: string }>,
    activeSet: Set<string | null | undefined>,
  ): Promise<void> {
    const { width, height } = deps.dimensions(deps.mainWindow);
    const liveKinds = new Map(live.map(({ name, kind }) => [name, kind]));
    deps.groups.clear();
    const previousPanels = new Map(deps.openPanels);
    deps.openPanels.clear();
    deps.previewFolds.clear();
    deps.gaps.clear();

    const populateWindow = (windowName: string, boxes: Array<Record<string, unknown>>) => {
      for (const box of boxes) {
        const views = ((box.views as string[] | undefined) ?? []).filter((panelId) => {
          const kind = liveKinds.get(panelId);
          return Boolean(kind && panelCatalog[kind]);
        });
        if (!views.length) continue;
        const id = String(box.id);
        const tabs = (box.tabs as string | undefined) ?? "standard";
        const edge = (box.edge as string | undefined) ?? defaultEdge(tabs);
        const activePanel = views.find((name) => activeSet.has(name)) ?? views[0] ?? null;
        deps.groups.set(id, { id, window: windowName, panels: [...views], activePanel, tabs, edge });
        for (const panelId of views) {
          const prev = previousPanels.get(panelId);
          deps.openPanels.set(panelId, {
            title: prev?.title ?? null, status: prev?.status ?? null,
            id: panelId, kind: liveKinds.get(panelId)!, group: id,
          });
        }
      }
    };

    const main = windows.find(({ name }) => name === deps.mainWindow) ?? { name: deps.mainWindow, rectangles: [] };
    const mainBoxes = (main.rectangles as Array<Record<string, unknown>> | undefined) ?? (presetBoxes(main as never, width, height) as unknown as Array<Record<string, unknown>>);
    populateWindow(deps.mainWindow, mainBoxes);
    deps.mainStage.controller.adopt(
      mainBoxes.filter((box) => deps.groups.has(String(box.id))).map((box) => ({ ...box })) as never,
      { size: { width, height }, inferLinks: Boolean(main.inferLinks ?? !main.rects) },
    );

    for (const winLayout of windows) {
      const winName = String(winLayout.name);
      if (winName === deps.mainWindow) continue;
      const saved = deps.state.value.windows.find((entry) => entry.name === winName);
      const dims = deps.dimensions(winName, saved);
      const boxes = (winLayout.rectangles as Array<Record<string, unknown>> | undefined) ?? (presetBoxes(winLayout as never, dims.width, dims.height) as unknown as Array<Record<string, unknown>>);
      populateWindow(winName, boxes);
      const activeBoxes = boxes.filter((box) => deps.groups.has(String(box.id)));
      if (activeBoxes.length || saved?.openWhenEmpty) {
        await deps.openSecondaryWindow(winName, {
          saved,
          plan: { name: winName, monitor: winLayout.monitor, state: saved?.state, rectangles: activeBoxes, width: dims.width, height: dims.height },
          inferLinks: Boolean(winLayout.inferLinks ?? !winLayout.rects),
        });
      }
    }

    deps.activeGroupId.value = deps.firstGroupIn(deps.mainWindow)?.id ?? [...deps.groups.keys()][0] ?? null;
    if (main.monitor) (window as Window & { wguiWindow?: { restore?: (g: Record<string, unknown>) => void } }).wguiWindow?.restore?.({ monitor: main.monitor });
    const numbers = live.map(({ name }) => Number(name.split("-").at(-1))).filter(Number.isFinite);
    if (numbers.length) deps.bumpNextId(Math.max(...numbers) + 1);
  }

  async function applyLayout(opened: Array<{ name: string; kind: string; group: string }> = []): Promise<void> {
    const plan = computeLayoutPlan(deps.mainWindow, EmptyLayout, deps.state.value, deps.groups, deps.openPanels, deps.defaultGroup, opened);
    await deps.arrangeTree(plan.placements, plan.activeByGroup, plan.emptyGeometry);
    await renderWindows(plan.visibleWindows, plan.available, plan.active);
  }

  async function restoreGroups(): Promise<void> {
    const { restored, live, activeSet } = buildRestoredWindows(deps.mainWindow, EmptyLayout, deps.state.value, deps.defaultGroup, deps.dimensions);
    await renderWindows(restored, live, activeSet);
  }

  function panelGroupsAreOpen(): boolean {
    const { groups: savedGroups, panels: savedPanels } = deps.state.value;
    const destinations = new Map(savedGroups.map(({ name, window }) => [name, window]));
    const desired = new Map(savedPanels.filter(({ kind }) => Boolean(panelCatalog[kind])).map(({ name, kind, group }) => [name, group ?? deps.defaultGroup(kind)]));
    return [...desired.values()].every((groupId) => deps.groups.has(groupId) && deps.groups.get(groupId)?.window === destinations.get(groupId)) &&
      [...deps.openPanels.values()].every((panel) => !desired.has(panel.id) || desired.get(panel.id) === panel.group);
  }

  function closeRemovedPanels(): void {
    const saved = new Set(deps.state.value.panels.map(({ name }) => name));
    closingFromTree = true;
    try {
      for (const panelId of [...deps.openPanels.keys()]) {
        if (!saved.has(panelId)) deps.closePanel(panelId);
      }
    } finally {
      closingFromTree = false;
    }
  }

  function showUnplacedPanels(): void {
    for (const { name, kind, group } of deps.state.value.panels) {
      if (!panelCatalog[kind] || deps.openPanels.has(name)) continue;
      const key = group ?? deps.defaultGroup(kind);
      const savedGroup = deps.state.value.groups.find((entry) => entry.name === key);
      const number = Number(name.split("-").at(-1));
      if (Number.isFinite(number)) deps.bumpNextId(number + 1);
      deps.placePanelInModel(name, kind, key, savedGroup?.window ?? deps.mainWindow);
    }
  }

  function finishArranging(save = false): void {
    setTimeout(() => {
      const current = appliedLayout === deps.layoutSignature.value && appliedEdits === deps.state.value.layoutEdits;
      if (save && current) showUnplacedPanels();
      arranging = false;
      if (save && current) void deps.saveLayout();
      if (appliedLayout !== deps.layoutSignature.value) void applySelectedLayout();
      else void applyTreeEdits();
      deps.openRequestedWindows();
    }, SaveDelayMs);
  }

  async function applySelectedLayout(): Promise<void> {
    if (arranging || deps.movingDivider() || !deps.ready.value || appliedLayout === deps.layoutSignature.value) return;
    deps.clearSaveTimer();
    arranging = true;
    appliedLayout = deps.layoutSignature.value;
    try {
      await deps.closeLayoutPopouts();
      appliedLayout = deps.layoutSignature.value;
      appliedEdits = deps.state.value.layoutEdits;
      await applyLayout();
      finishArranging(true);
    } catch (failure) {
      console.warn("layout was not applied", failure);
      finishArranging();
    }
  }

  async function applyTreeEdits(): Promise<void> {
    if (!deps.isComposed() || arranging || !deps.ready.value ||
        appliedLayout !== deps.layoutSignature.value || appliedEdits === deps.state.value.layoutEdits) return;
    if (deps.movingDivider()) return;
    deps.clearSaveTimer();
    const structureChanged = deps.state.value.layoutStructureEdit > appliedEdits;
    if (!structureChanged || panelGroupsAreOpen()) {
      appliedEdits = deps.state.value.layoutEdits;
      if (structureChanged) {
        closeRemovedPanels();
        showUnplacedPanels();
        for (const saved of deps.state.value.groups) {
          const group = deps.groups.get(saved.name);
          if (group && saved.active && group.panels.includes(saved.active)) group.activePanel = saved.active;
        }
      }
      deps.updateAreas();
      deps.scheduleSaveTimer(false);
      return;
    }
    arranging = true;
    try {
      await deps.closeLayoutPopouts();
      appliedEdits = deps.state.value.layoutEdits;
      await restoreGroups();
      finishArranging(true);
    } catch (failure) {
      console.warn("workspace edit was not displayed", failure);
      finishArranging();
    }
  }

  async function arrange(): Promise<void> {
    arranging = true;
    const main = deps.state.value.windows.find((w) => w.name === deps.mainWindow);
    const { width: savedWidth } = nativeWindowGeometry(main);
    appliedLayout = deps.layoutSignature.value;
    appliedEdits = deps.state.value.layoutEdits;
    try {
      if (deps.state.value.groups.some(({ left, top, right, bottom }) => right > left && bottom > top)) await restoreGroups();
      else await applyLayout(!savedWidth && !deps.state.value.panels.length ? await deps.openInitialPanels() : []);
    } catch (failure) {
      console.warn("saved layout was not restored", failure);
      deps.groups.clear();
      deps.openPanels.clear();
      deps.mainStage.controller.adopt([]);
    }
    finishArranging(true);
  }

  watch(() => deps.state.value.layoutEdits, () => { void applyTreeEdits(); });
  watch(deps.layoutSignature, () => { if (appliedLayout) void applySelectedLayout(); });

  return {
    isArranging: () => arranging, isClosingFromTree: () => closingFromTree,
    getAppliedLayout: () => appliedLayout, getAppliedEdits: () => appliedEdits,
    arrange, applySelectedLayout, applyTreeEdits,
  };
}
