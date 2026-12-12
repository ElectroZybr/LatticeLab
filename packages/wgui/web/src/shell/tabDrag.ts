import type { Ref } from "vue";
import { getZoomFactor } from "../theme.js";
import type { ShellGroup, ShellPanel } from "./chrome.ts";

const EdgeMargin = 2;

interface StageController {
  setHovered: (value: unknown) => void;
  placeInEmpty: (emptyId: string, groupId: string) => void;
  shiftToHalf: (groupId: string, zone: string, view: Window | null | undefined) => void;
  splitGroup: (targetGroupId: string, zone: string, groupId: string, create?: boolean) => void;
}

export interface TabDragDeps {
  mainWindow: string;
  minWindowWidth: number;
  minWindowHeight: number;
  dragging: Ref<boolean>;
  activeGroupId: Ref<string | null>;
  groups: Map<string, ShellGroup>;
  openPanels: Map<string, ShellPanel>;
  groupEls: Map<string, HTMLElement>;
  mainStage: { controller: StageController };
  secondaryWindows: Map<string, { stage: { controller: StageController } }>;
  viewForWindowName: (name: string) => Window | null | undefined;
  isGroupCollapsed: (groupId: string) => boolean;
  allocateGroupName: () => string;
  placePanelInModel: (name: string, kind: string, groupId: string, windowName: string, opts?: { insertAt?: number }) => void;
  closePanel: (panelId: string) => void;
  openSecondaryWindow: (name: string, opts: Record<string, unknown>) => Promise<unknown>;
  scheduleSave: (opts?: { immediate?: boolean }) => void;
  t: (key: string) => string;
}

export function createTabDrag(deps: TabDragDeps) {
  let activeDrag: { panelId: string; groupId: string } | null = null;
  let outside = false;
  let dropped = false;
  let nearEdge = false;

  function canDetach(panelId: string): boolean {
    const panel = deps.openPanels.get(panelId);
    const group = panel ? deps.groups.get(panel.group) : null;
    if (!group) return false;
    if (group.window === deps.mainWindow) return true;
    return [...deps.openPanels.values()].some((other) => other.id !== panelId && deps.groups.get(other.group)?.window === group.window);
  }

  async function popOut(panelId: string): Promise<void> {
    if (!canDetach(panelId)) return;
    const panel = deps.openPanels.get(panelId);
    const sourceGroup = panel ? deps.groups.get(panel.group) : null;
    if (!panel || !sourceGroup) return;
    const sourceEl = deps.groupEls.get(sourceGroup.id);
    const target = deps.viewForWindowName(sourceGroup.window) ?? window;
    const bounds = sourceEl?.getBoundingClientRect() ?? { left: 100, top: 100, width: 640, height: 480 };
    const zoom = getZoomFactor();
    const winName = `popout-${crypto.randomUUID().slice(0, 8)}`;
    const newGroupId = deps.allocateGroupName();
    const geometry = {
      x: target.screenX + Math.round(bounds.left * zoom),
      y: target.screenY + Math.round(bounds.top * zoom),
      width: Math.max(Math.round(bounds.width * zoom), deps.minWindowWidth),
      height: Math.max(Math.round(bounds.height * zoom), deps.minWindowHeight),
    };
    deps.placePanelInModel(panel.id, panel.kind, newGroupId, winName);
    await deps.openSecondaryWindow(winName, {
      geometry,
      rectangles: [{ id: newGroupId, x: 0, y: 0, w: geometry.width, h: geometry.height }],
      inferLinks: true,
    });
    deps.scheduleSave({ immediate: true });
  }

  function applyTabs(group: ShellGroup, tabs: string, edge: string): void {
    group.tabs = tabs;
    group.edge = edge;
    deps.scheduleSave();
  }

  function resolveTabContext(panelId: string, groupId: string) {
    const group = deps.groups.get(groupId);
    const panel = deps.openPanels.get(panelId);
    if (!group || !panel) return null;
    const currentCollapsed = deps.isGroupCollapsed(groupId);
    const others = group.panels.filter((id) => id !== panelId);
    const styleOptions = ["standard", "segments", "title", "icons"].map((value) => ({ value, label: deps.t(`tabs.kind.${value}`) }));
    const edgeOptions = ["top", "bottom", "left", "right"].map((value) => ({ value, label: deps.t(`tabs.edge.${value}`) }));
    return {
      windowName: group.window,
      groupName: groupId,
      panelName: panelId,
      panelKind: panel.kind,
      commands: {
        popout: { disabled: !canDetach(panelId), run: () => popOut(panelId) },
        close: { run: () => deps.closePanel(panelId) },
        close_others: { disabled: !others.length, run: () => others.forEach((other) => deps.closePanel(other)) },
        tabs_style: { hidden: currentCollapsed, value: group.tabs, choices: styleOptions, run: (tabs: string) => applyTabs(group, tabs, group.edge) },
        tabs_edge: { hidden: currentCollapsed, value: group.edge, choices: edgeOptions, run: (edge: string) => applyTabs(group, group.tabs, edge) },
      },
    };
  }

  function stopDragging(): void {
    deps.dragging.value = false;
    deps.mainStage.controller.setHovered(null);
    for (const win of deps.secondaryWindows.values()) win.stage.controller.setHovered(null);
  }

  function startTabDrag(payload: { panelId: string; groupId: string }): void {
    activeDrag = payload;
    deps.dragging.value = true;
    outside = dropped = nearEdge = false;
  }

  function handleDrop(drop: { stage: StageController; targetGroupId?: string; targetPanelId?: string; after?: boolean; emptyId?: string; zone: string }): void {
    const { stage, targetGroupId, targetPanelId, after, emptyId, zone } = drop;
    dropped = true;
    const payload = activeDrag;
    activeDrag = null;
    stopDragging();
    if (!payload) return;
    const panel = deps.openPanels.get(payload.panelId);
    const sourceGroup = panel ? deps.groups.get(panel.group) : null;
    if (!panel || !sourceGroup) return;
    const targetWindowName = targetGroupId
      ? deps.groups.get(targetGroupId)?.window
      : (stage === deps.mainStage.controller ? deps.mainWindow : [...deps.secondaryWindows].find(([, w]) => w.stage.controller === stage)?.[0]);
    if (!targetWindowName) return;

    if (zone === "tab" && targetGroupId) {
      const dest = deps.groups.get(targetGroupId);
      if (!dest) return;
      if (dest.id === sourceGroup.id) {
        const fromIndex = dest.panels.indexOf(panel.id);
        if (fromIndex < 0) return;
        let toIndex = targetPanelId ? dest.panels.indexOf(targetPanelId) + (after ? 1 : 0) : dest.panels.length;
        if (toIndex > fromIndex) toIndex -= 1;
        dest.panels.splice(fromIndex, 1);
        dest.panels.splice(Math.max(0, toIndex), 0, panel.id);
        dest.activePanel = panel.id;
        deps.scheduleSave();
        return;
      }
      const targetIdx = targetPanelId ? dest.panels.indexOf(targetPanelId) + (after ? 1 : 0) : dest.panels.length;
      deps.placePanelInModel(panel.id, panel.kind, targetGroupId, targetWindowName, { insertAt: Math.max(0, targetIdx) });
      deps.scheduleSave();
      return;
    }

    if (zone === "center" && targetGroupId) {
      if (panel.group === targetGroupId) return;
      deps.placePanelInModel(panel.id, panel.kind, targetGroupId, targetWindowName);
      deps.scheduleSave();
      return;
    }

    if (zone === "empty" && emptyId) {
      if (sourceGroup.panels.length === 1 && sourceGroup.window === targetWindowName) {
        stage.placeInEmpty(emptyId, sourceGroup.id);
        deps.activeGroupId.value = sourceGroup.id;
        return;
      }
      const newGroupId = deps.allocateGroupName();
      deps.placePanelInModel(panel.id, panel.kind, newGroupId, targetWindowName);
      stage.placeInEmpty(emptyId, newGroupId);
      return;
    }

    if (targetGroupId && (zone === "left" || zone === "right" || zone === "top" || zone === "bottom")) {
      if (sourceGroup.id === targetGroupId && sourceGroup.panels.length === 1) {
        stage.shiftToHalf(targetGroupId, zone, deps.viewForWindowName(targetWindowName));
        return;
      }
      if (sourceGroup.panels.length === 1 && sourceGroup.window === targetWindowName) {
        stage.splitGroup(targetGroupId, zone, sourceGroup.id);
        deps.activeGroupId.value = sourceGroup.id;
        return;
      }
      const newGroupId = deps.allocateGroupName();
      deps.placePanelInModel(panel.id, panel.kind, newGroupId, targetWindowName);
      stage.splitGroup(targetGroupId, zone, newGroupId, true);
    }
  }

  const windowOf = (event: Event): Window => (event.target as Node | null)?.ownerDocument?.defaultView ?? window;
  const heightOf = (view: Window): number => view.document.documentElement.clientHeight;

  const listeners: Record<string, EventListener> = {
    dragstart: () => { deps.dragging.value = true; outside = dropped = nearEdge = false; },
    dragover: (raw) => {
      const event = raw as DragEvent;
      const view = windowOf(event);
      const { clientX: x, clientY: y } = event;
      nearEdge = x < EdgeMargin || y < EdgeMargin || x > view.innerWidth - EdgeMargin || y > heightOf(view) - EdgeMargin;
      outside = false;
    },
    dragleave: (raw) => { if (!(raw as DragEvent).relatedTarget) outside = true; },
    drop: () => { dropped = true; setTimeout(stopDragging); },
    dragend: (raw) => {
      const event = raw as DragEvent;
      stopDragging();
      const view = windowOf(event);
      const beyond = event.clientX < 0 || event.clientY < 0 || event.clientX > view.innerWidth || event.clientY > heightOf(view);
      const released = !dropped && (outside || nearEdge || beyond);
      const detachedId = released && activeDrag?.panelId ? activeDrag.panelId : null;
      activeDrag = null;
      if (detachedId) void popOut(detachedId);
    },
    pointermove: () => { if (deps.dragging.value) stopDragging(); },
  };

  function watchDrags(target: EventTarget): () => void {
    Object.entries(listeners).forEach(([name, listener]) => target.addEventListener(name, listener, true));
    return () => Object.entries(listeners).forEach(([name, listener]) => target.removeEventListener(name, listener, true));
  }

  return { resolveTabContext, startTabDrag, handleDrop, watchDrags, stopDragging };
}
