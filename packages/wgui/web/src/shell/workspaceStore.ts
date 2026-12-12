import { computed, reactive, ref, shallowReactive, shallowRef, type Ref, type ShallowRef } from "vue";
import { createStage, defaultEdge } from "../../packages/panes/src/index.ts";
import { PanelMinimum } from "../registry.js";
import { panelCatalog, type ShellGroup, type ShellPanel, type StageBinding } from "./types.ts";
import { addPanelAction, removePanelAction } from "./workspaceActions.ts";

export interface WorkspaceStoreDeps {
  mainWindow: string;
  minWindowWidth: number;
  minWindowHeight: number;
  state: Readonly<ShallowRef<{ snapPx: number }>>;
  ready: Ref<boolean>;
  isArranging: () => boolean;
  isClosingFromTree: () => boolean;
  stageForWindowName: (name: string) => StageBinding | null;
  stageElementForWindow: (name: string) => HTMLElement | null;
  requestFold: (op: "foldBoundary" | "toggleFold", fields: Record<string, unknown>) => Promise<unknown>;
  scheduleSave: (opts?: { immediate?: boolean }) => void;
}

export function createWorkspaceStore(deps: WorkspaceStoreDeps) {
  let nextId = 1;
  const groups = reactive(new Map<string, ShellGroup>());
  const openPanels = reactive(new Map<string, ShellPanel>());
  const activeGroupId = ref<string | null>(null);
  const groupHosts = shallowReactive(new Map<string, HTMLElement>());
  const groupEls = new Map<string, HTMLElement>();
  const previewFolds = reactive(new Map<string, Record<string, unknown>>());
  const gaps = reactive(new Map<string, number>());
  const openPanelList = computed(() => [...openPanels.values()].filter((panel) => Boolean(panelCatalog[panel.kind])));

  function createStageBinding(windowName: string, getEl: () => HTMLElement | null): StageBinding {
    const controller = createStage({
      minimumWidth: PanelMinimum.width,
      minimumHeight: PanelMinimum.height,
      snapReach: () => deps.state.value.snapPx,
      getStyle: (id) => {
        const group = groups.get(id);
        return group ? { tabs: group.tabs, edge: group.edge as "top" | "bottom" | "left" | "right" } : undefined;
      },
      requestFold: deps.requestFold,
      onFoldPreview: (folds) => {
        const next = new Map(folds.map((entry) => [entry.group, entry as unknown as Record<string, unknown>]));
        for (const key of [...previewFolds.keys()]) {
          if (!next.has(key)) previewFolds.delete(key);
        }
        for (const [key, entry] of next) {
          if (groups.get(key)?.window === windowName) previewFolds.set(key, entry);
        }
      },
      onChange: () => deps.scheduleSave(),
    });
    const snapshot = shallowRef(controller.getSnapshot());
    const stop = controller.subscribe(() => {
      snapshot.value = controller.getSnapshot();
      const emptyCount = snapshot.value.empties.length;
      if (emptyCount) gaps.set(windowName, emptyCount);
      else gaps.delete(windowName);
    });
    const resize = () => {
      const el = getEl();
      if (el?.clientWidth && el.clientHeight) controller.resized(el.clientWidth, el.clientHeight);
    };
    return { controller, snapshot, stop, resize };
  }

  const defaultGroup = (kind: string): string => panelCatalog[kind]?.group ?? "unassigned";
  const allocateGroupName = (preferred?: string): string =>
    preferred && !groups.has(preferred) ? preferred : `group-${crypto.randomUUID()}`;
  const allocPanelId = (kind: string): string => `${kind}-${nextId++}`;
  const bumpNextId = (value: number): void => {
    if (Number.isFinite(value)) nextId = Math.max(nextId, value);
  };

  function firstGroupIn(windowName: string): ShellGroup | null {
    for (const group of groups.values()) {
      if (group.window === windowName) return group;
    }
    return null;
  }

  function isGroupCollapsed(groupId: string): boolean {
    const group = groups.get(groupId);
    return Boolean(group && deps.stageForWindowName(group.window)?.snapshot.value.areas.find((a) => a.group === groupId)?.collapsed);
  }

  function registerGroupHost(groupId: string, el: HTMLElement | null, prev?: HTMLElement | null): void {
    if (el) groupHosts.set(groupId, el);
    else if (!prev || groupHosts.get(groupId) === prev) groupHosts.delete(groupId);
  }

  function registerGroupEl(groupId: string, el: HTMLElement | null, prev?: HTMLElement | null): void {
    if (el) groupEls.set(groupId, el);
    else if (!prev || groupEls.get(groupId) === prev) groupEls.delete(groupId);
  }

  function ensureGroup(
    id: string,
    windowName: string,
    { tabs = "standard", edge = defaultEdge(tabs) }: { tabs?: string; edge?: string } = {},
  ): ShellGroup {
    let group = groups.get(id);
    if (!group) {
      group = { id, window: windowName, panels: [], activePanel: null, tabs, edge };
      groups.set(id, group);
    } else {
      group.window = windowName;
    }
    return group;
  }

  function removePanelFromGroup(panelId: string): string | null {
    const panel = openPanels.get(panelId);
    if (!panel) return null;
    const group = groups.get(panel.group);
    if (!group) return null;
    const index = group.panels.indexOf(panelId);
    if (index >= 0) group.panels.splice(index, 1);
    if (group.activePanel === panelId) {
      group.activePanel = group.panels[Math.min(index, group.panels.length - 1)] ?? null;
    }
    if (!group.panels.length) {
      groups.delete(group.id);
      if (activeGroupId.value === group.id) activeGroupId.value = firstGroupIn(group.window)?.id ?? null;
      deps.stageForWindowName(group.window)?.controller.removeGroup(group.id);
    }
    return group.id;
  }

  function closePanel(panelId: string): void {
    if (!openPanels.has(panelId)) return;
    openPanels.delete(panelId);
    removePanelFromGroup(panelId);
    if (!deps.isArranging() && !deps.isClosingFromTree()) {
      removePanelAction(panelId).catch(() => {});
    }
  }

  function selectGroup(groupId: string): void {
    if (groups.has(groupId)) activeGroupId.value = groupId;
  }

  function selectPanel(groupId: string, panelId: string): void {
    const group = groups.get(groupId);
    if (!group || !group.panels.includes(panelId)) return;
    activeGroupId.value = groupId;
    if (group.activePanel !== panelId) {
      group.activePanel = panelId;
      deps.scheduleSave();
    }
  }

  async function toggleGroupFold(groupId: string, wasSelected: boolean): Promise<boolean> {
    const group = groups.get(groupId);
    if (!group) return false;
    const style = { tabs: group.tabs, edge: group.edge as "top" | "bottom" | "left" | "right" };
    return await (deps.stageForWindowName(group.window)?.controller.toggleFold(groupId, style, wasSelected) ?? false);
  }

  function placePanelInModel(
    name: string,
    kind: string,
    groupId: string,
    windowName: string,
    { insertAt, activate = true }: { insertAt?: number; activate?: boolean } = {},
  ): void {
    const existing = openPanels.get(name);
    if (existing && existing.group !== groupId) removePanelFromGroup(name);
    const group = ensureGroup(groupId, windowName);
    if (!group.panels.includes(name)) {
      const pos = insertAt !== undefined ? Math.max(0, Math.min(insertAt, group.panels.length)) : group.panels.length;
      group.panels.splice(pos, 0, name);
    }
    if (activate || !group.activePanel) group.activePanel = name;
    if (existing) Object.assign(existing, { kind, group: groupId });
    else openPanels.set(name, { id: name, kind, group: groupId, title: null, status: null });
    activeGroupId.value = groupId;
  }

  function open(
    component: string,
    { windowName = deps.mainWindow, emptyId = null, groupId = null }: { windowName?: string; emptyId?: string | null; groupId?: string | null } = {},
  ): ShellPanel | null {
    if (!deps.ready.value || !panelCatalog[component]) return null;
    const stage = deps.stageForWindowName(windowName);
    const name = allocPanelId(component);
    let targetGroup = groupId;
    let needsFullAdopt = false;
    let targetEmpty = emptyId;
    if (!targetGroup) {
      if (!targetEmpty) targetEmpty = stage?.controller.freePlace()?.id ?? null;
      if (targetEmpty) {
        targetGroup = allocateGroupName(defaultGroup(component));
      } else {
        const active = activeGroupId.value ? groups.get(activeGroupId.value) : null;
        const fallback = (active?.window === windowName ? active : null) ?? firstGroupIn(windowName);
        if (fallback) targetGroup = fallback.id;
        else {
          targetGroup = allocateGroupName(defaultGroup(component));
          needsFullAdopt = true;
        }
      }
    }
    placePanelInModel(name, component, targetGroup, windowName);
    if (targetEmpty) {
      stage?.controller.placeInEmpty(targetEmpty, targetGroup);
    } else if (needsFullAdopt && stage) {
      const el = deps.stageElementForWindow(windowName);
      const w = el?.clientWidth || deps.minWindowWidth;
      const h = el?.clientHeight || deps.minWindowHeight;
      stage.controller.adopt([{ id: targetGroup, x: 0, y: 0, w, h }], { size: { width: w, height: h }, inferLinks: true });
    }
    addPanelAction(name, component, targetGroup, windowName).catch((failure: { message?: string }) => {
      console.warn("panel was not created", failure.message);
      closePanel(name);
    });
    return openPanels.get(name) ?? null;
  }

  return {
    groups, openPanels, openPanelList, activeGroupId, groupHosts, groupEls, previewFolds, gaps,
    createStageBinding, defaultGroup, allocateGroupName, allocPanelId, bumpNextId, firstGroupIn,
    isGroupCollapsed, registerGroupHost, registerGroupEl, ensureGroup, removePanelFromGroup,
    closePanel, selectGroup, selectPanel, toggleGroupFold, placePanelInModel, open,
  };
}
