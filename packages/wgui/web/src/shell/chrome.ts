import { computed, type ComputedRef, type Ref, type ShallowRef } from "vue";
import { PanelMinimum, titleBarWidgets } from "../registry.js";
import { combineWindowTitleBar, resolveTitleBar } from "../titleBarActions.js";

export interface ShellGroup {
  id: string;
  window: string;
  panels: string[];
  activePanel: string | null;
  tabs: string;
  edge: string;
}

export interface ShellPanel {
  id: string;
  kind: string;
  group: string;
  title: string | null;
  status: string | null;
}

interface StageArea {
  group?: string | null;
  x: number;
  y: number;
  w: number;
  h: number;
  collapsed?: unknown;
}

interface StageBinding {
  snapshot: Readonly<Ref<{ areas: StageArea[] }>>;
}

interface SecondaryWindowEntry {
  view: Window;
  stage: StageBinding;
}

interface ChromeState {
  connected: boolean;
  selected: number | null;
  selectedPath?: string;
  windowBar?: unknown;
  panelBars?: Record<string, unknown>;
  windows: Array<{ name: string; titleBar?: unknown }>;
  groups: Array<{ name: string; titleBar?: unknown }>;
}

export interface ChromeDeps {
  mainWindow: string;
  state: Readonly<ShallowRef<ChromeState>>;
  ready: Ref<boolean>;
  panelsLoaded: Ref<boolean>;
  connection: ComputedRef<unknown>;
  groups: Map<string, ShellGroup>;
  openPanels: Map<string, ShellPanel>;
  previewFolds: Map<string, unknown>;
  mainStage: StageBinding;
  secondaryWindows: Map<string, SecondaryWindowEntry>;
  stageForWindowName: (name: string) => StageBinding | null;
  nameOfWindow: (view: Window | null | undefined) => string | null;
}

export function createWindowChrome(deps: ChromeDeps) {
  const windowDefaultBar = computed(() => resolveTitleBar(deps.state.value.windowBar, titleBarWidgets));
  const titleBars = computed(() => new Map(deps.state.value.windows.flatMap(({ name, titleBar }) => {
    const resolved = resolveTitleBar(titleBar, titleBarWidgets);
    return resolved ? [[name, resolved] as const] : [];
  })));
  const panelBars = computed(() => new Map(Object.entries(deps.state.value.panelBars ?? {}).flatMap(([kind, titleBar]) => {
    const resolved = resolveTitleBar(titleBar, titleBarWidgets);
    return resolved ? [[kind, resolved] as const] : [];
  })));
  const groupBars = computed(() => new Map(deps.state.value.groups.flatMap(({ name, titleBar }) => {
    const resolved = resolveTitleBar(titleBar, titleBarWidgets);
    return resolved ? [[name, resolved] as const] : [];
  })));
  const windowControlsItems = computed(() => (windowDefaultBar.value
    ? [...windowDefaultBar.value.zones.left, ...windowDefaultBar.value.zones.center, ...windowDefaultBar.value.zones.right]
    : []));

  function groupZoneItems(groupId: string, zone: "left" | "center" | "right"): unknown[] {
    const group = deps.groups.get(groupId);
    if (!group) return [];
    const stage = deps.stageForWindowName(group.window);
    const area = stage?.snapshot.value.areas.find((a) => a.group === groupId);
    if (area?.collapsed || deps.previewFolds.has(groupId)) return [];
    const activePanel = group.activePanel ? deps.openPanels.get(group.activePanel) : undefined;
    return [
      ...(activePanel ? panelBars.value.get(activePanel.kind)?.zones[zone] ?? [] : []),
      ...(groupBars.value.get(groupId)?.zones[zone] ?? []),
    ];
  }

  function windowControlsContext(target: Window) {
    return {
      windowName: deps.nameOfWindow(target) ?? deps.mainWindow,
      ready: deps.ready.value && deps.panelsLoaded.value && deps.state.value.connected,
      connection: deps.connection.value,
    };
  }

  function groupHeaderContext(groupId: string) {
    const group = deps.groups.get(groupId);
    const activePanel = group?.activePanel ? deps.openPanels.get(group.activePanel) : undefined;
    return {
      windowName: group?.window ?? deps.mainWindow,
      groupName: groupId,
      panelName: activePanel?.id ?? "",
      panelKind: activePanel?.kind ?? "",
      selected: deps.state.value.selected,
      selectedPath: deps.state.value.selectedPath ?? "",
      ready: deps.ready.value && deps.panelsLoaded.value && deps.state.value.connected,
      connection: deps.connection.value,
    };
  }

  function windowChrome(name: string, target: Window | null | undefined, stageSnapshot: { areas: StageArea[] } | null | undefined) {
    const ownBar = titleBars.value.get(name);
    const hasNative = Boolean((target as Window & { wguiWindow?: unknown } | null)?.wguiWindow);
    const useDefaultBar = hasNative && deps.state.value.connected && Boolean(windowDefaultBar.value);
    if (ownBar) {
      return {
        titleBar: combineWindowTitleBar(ownBar, windowDefaultBar.value, useDefaultBar),
        fallbackControls: hasNative && !useDefaultBar && !ownBar.zones.right.length,
        className: "",
      };
    }
    if (!hasNative) return { className: "window-without-header" };
    const area = stageSnapshot?.areas.reduce<StageArea | null>(
      (right, candidate) => (candidate.y === 0 && (!right || candidate.x > right.x) ? candidate : right),
      null,
    );
    const group = area?.group ? deps.groups.get(area.group) : null;
    if (group && area && area.w >= PanelMinimum.width && !area.collapsed && (group.edge ?? "top") === "top" && group.tabs !== "none") {
      return { tabGroup: group.id, className: "window-without-header" };
    }
    return {
      titleBar: useDefaultBar ? windowDefaultBar.value : null,
      fallbackControls: !useDefaultBar,
      className: "window-with-compact-header",
    };
  }

  const mainChrome = computed(() => windowChrome(deps.mainWindow, window, deps.mainStage.snapshot.value));
  const popoutChrome = computed(() => new Map([...deps.secondaryWindows].map(([name, win]) =>
    [name, windowChrome(name, win.view, win.stage.snapshot.value)])));

  const tabWindowControls = computed(() => {
    const controls = new Map<string, { target: Window; items: unknown[]; context: ReturnType<typeof windowControlsContext> }>();
    const items = deps.state.value.connected ? windowControlsItems.value : [];
    const attach = (chrome: { tabGroup?: string }, target: Window | undefined) => {
      if (chrome.tabGroup && target) controls.set(chrome.tabGroup, { target, items, context: windowControlsContext(target) });
    };
    attach(mainChrome.value, window);
    for (const [name, chrome] of popoutChrome.value) {
      attach(chrome, deps.secondaryWindows.get(name)?.view);
    }
    return controls;
  });

  return { groupZoneItems, groupHeaderContext, mainChrome, popoutChrome, tabWindowControls };
}
