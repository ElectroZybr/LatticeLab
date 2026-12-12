import { nextTick, shallowReactive, watch, type Ref, type ShallowRef } from "vue";
import { scaleAreas } from "../../packages/panes/src/index.ts";
import { activeContextMenu, closeContextMenu, watchContextMenu } from "../controls/contextMenu.js";
import { watchWebKeybinds } from "../controls/keybinds.js";
import { watchInput } from "../input.js";
import { localeWindow } from "../locale.js";
import { PanelMinimum } from "../registry.js";
import { themeWindow } from "../theme.js";
import {
  copyNonThemeStyles,
  nativeWindowGeometry,
  restoreMainWindow as restoreMainNativeWindow,
  waitForWindowLoad,
  type SavedWindowEntry,
  type SecondaryWindowEntry,
  type ShellGroup,
  type ShellPanel,
  type StageBinding,
  type WguiWindow,
} from "./types.ts";
import { removeWindowAction, reportWindowStateAction } from "./workspaceActions.ts";

export interface WindowManagerDeps {
  mainWindow: string;
  minWindowWidth: number;
  minWindowHeight: number;
  resizeWaitMs: number;
  state: Readonly<ShallowRef<{ connected: boolean; windows: SavedWindowEntry[] }>>;
  mainStage: StageBinding;
  mainStageEl: Readonly<Ref<HTMLElement | null>>;
  groups: Map<string, ShellGroup>;
  openPanels: Map<string, ShellPanel>;
  gaps: Map<string, number>;
  isComposed: () => boolean;
  isArranging: () => boolean;
  isUnloading: () => boolean;
  createStageBinding: (name: string, getEl: () => HTMLElement | null) => StageBinding;
  closePanel: (panelId: string) => void;
  watchDrags: (doc: Document) => () => void;
  handleNavVerb: (verb: string, view: Window) => boolean;
  watchWindowFocus: (view: Window) => () => void;
  contextMenuOptions: (view: Window) => Record<string, unknown>;
  tControls: (key: string) => string;
}

export function createWindowManager(deps: WindowManagerDeps) {
  const secondaryWindows = shallowReactive(new Map<string, SecondaryWindowEntry>());
  const openingWindows = new Set<string>();
  const closingWindows = new Set<string>();
  const trackedWindows = new Map<string, WguiWindow>();
  const appliedWindowRevisions = new WeakMap<Window, number>();
  const popoutUrl = new URL("popout.html", location.href).href;

  const stageForWindowName = (name: string): StageBinding | null =>
    name === deps.mainWindow ? deps.mainStage : secondaryWindows.get(name)?.stage ?? null;
  const allStages = (): Array<[string, StageBinding]> => [
    [deps.mainWindow, deps.mainStage],
    ...[...secondaryWindows].map(([n, w]): [string, StageBinding] => [n, w.stage]),
  ];
  const viewForWindowName = (name: string): WguiWindow | null =>
    name === deps.mainWindow ? (window as WguiWindow) : secondaryWindows.get(name)?.view ?? null;
  const stageElementForWindow = (name: string): HTMLElement | null =>
    name === deps.mainWindow ? deps.mainStageEl.value : secondaryWindows.get(name)?.stageEl?.el ?? null;
  const movingDivider = (): boolean =>
    Boolean(deps.mainStage.snapshot.value.held || [...secondaryWindows.values()].some((w) => w.stage.snapshot.value.held));

  function nameOfWindow(target: Window | null | undefined): string | null {
    if (target === window) return deps.mainWindow;
    for (const [name, entry] of secondaryWindows) {
      if (entry.view === target) return name;
    }
    return null;
  }

  function dimensions(name: string, saved?: SavedWindowEntry): { width: number; height: number } {
    const width = deps.mainStageEl.value?.clientWidth || window.innerWidth;
    const height = deps.mainStageEl.value?.clientHeight || window.innerHeight;
    if (name === deps.mainWindow) return { width, height };
    const [savedWidth, savedHeight] = saved?.size ?? [];
    return {
      width: savedWidth && savedWidth > 0 ? savedWidth : Math.max(deps.minWindowWidth, Math.round(width * 0.65)),
      height: savedHeight && savedHeight > 0 ? savedHeight : Math.max(deps.minWindowHeight, Math.round(height * 0.75)),
    };
  }

  const requestedWindow = (name: string) => deps.state.value.windows.find((entry) => entry.name === name && entry.openWhenEmpty);
  const isEmptyRequestedWindow = (name: string): boolean => {
    const win = secondaryWindows.get(name);
    return Boolean(requestedWindow(name) && win?.stage.snapshot.value.areas.every(({ group }) => group === null));
  };

  async function removeRequestedWindow(name: string): Promise<void> {
    closingWindows.add(name);
    try {
      await removeWindowAction(name);
    } catch (failure: unknown) {
      closingWindows.delete(name);
      console.warn("window was not removed", (failure as { message?: string })?.message);
    }
  }

  function applyWindowRequests(windows: SavedWindowEntry[]): void {
    for (const { name, geometryRequest } of windows) {
      const target = trackedWindows.get(name);
      if (!target || !geometryRequest || appliedWindowRevisions.get(target) === geometryRequest.revision) continue;
      target.wguiWindow?.restore?.({ ...nativeWindowGeometry(geometryRequest.values), revision: geometryRequest.revision });
      appliedWindowRevisions.set(target, geometryRequest.revision);
    }
  }

  function trackWindow(name: string, target: WguiWindow): void {
    if (!target.wguiWindow) return;
    trackedWindows.set(name, target);
    target.wguiWindow.onState?.(({ revision, x, y, width, height, state: winState }) => {
      if (trackedWindows.get(name) !== target) return;
      const geometry: Record<string, unknown> = { size: [width, height], state: winState };
      if (Number.isFinite(x) && Number.isFinite(y)) geometry.position = [x, y];
      const viewport = stageElementForWindow(name);
      const groupMinimum: [number, number] | undefined = viewport?.clientWidth && viewport.clientHeight
        ? [PanelMinimum.width / viewport.clientWidth, PanelMinimum.height / viewport.clientHeight]
        : undefined;
      reportWindowStateAction(name, geometry, revision, groupMinimum).catch(() => {});
    });
    applyWindowRequests(deps.state.value.windows);
  }

  const restoreMainWindow = (saved?: SavedWindowEntry) => restoreMainNativeWindow(saved, deps.resizeWaitMs);

  async function openSecondaryWindow(
    name: string,
    { geometry, rectangles = [], inferLinks = false, saved, plan }: Record<string, unknown> = {},
  ): Promise<SecondaryWindowEntry | null> {
    if (secondaryWindows.has(name) || openingWindows.has(name)) return secondaryWindows.get(name) ?? null;
    openingWindows.add(name);
    const savedWin = saved as SavedWindowEntry | undefined;
    const winPlan = plan as { state?: string; monitor?: unknown; rectangles: unknown[]; width: number; height: number } | undefined;
    try {
      const geom = (geometry as ReturnType<typeof nativeWindowGeometry> | undefined) ?? nativeWindowGeometry(savedWin);
      const dims = dimensions(name, savedWin);
      const width = geom.width ?? dims.width;
      const height = geom.height ?? dims.height;
      const left = geom.x ?? window.screenX + 32;
      const top = geom.y ?? window.screenY + 48;
      const child = window.open(popoutUrl, "", `left=${left},top=${top},width=${width},height=${height}`) as WguiWindow | null;
      if (!child) throw new Error(`Could not open window '${name}'`);
      await waitForWindowLoad(child, popoutUrl);
      copyNonThemeStyles(document, child.document);
      themeWindow(child);
      localeWindow(child);
      child.document.body.className = "workspace area-popout";
      child.wguiWindow?.setName?.(name);
      if (winPlan) child.wguiWindow?.restore?.({ state: winPlan.state, monitor: winPlan.monitor });
      else if (savedWin) child.wguiWindow?.restore?.({ ...geom, width, height });

      const stage = deps.createStageBinding(name, () => entry.stageEl?.el ?? null);
      const onKey = (event: KeyboardEvent) => stage.controller.setTearing(event.ctrlKey);
      const onBeforeUnload = () => {
        if ((activeContextMenu.value as { view?: Window } | null)?.view === child) closeContextMenu();
        closeSecondaryWindow(name, { fromCloseEvent: true });
      };
      const entry: SecondaryWindowEntry = {
        name, view: child, stage, stageEl: null, observer: null, onBeforeUnload,
        cleanups: [
          deps.watchDrags(child.document), watchInput(child) as unknown as (() => void) | undefined,
          (watchWebKeybinds as unknown as (v: Window, cb: (verb: string) => boolean) => () => void)(child, (verb) => deps.handleNavVerb(verb, child)),
          deps.watchWindowFocus(child),
          (watchContextMenu as unknown as (v: Window, t: (k: string) => string, o: () => Record<string, unknown>) => () => void)(child, deps.tControls, () => deps.contextMenuOptions(child)),
        ],
      };
      const ac = new child.AbortController();
      child.addEventListener("keydown", onKey, { capture: true, signal: ac.signal });
      child.addEventListener("keyup", onKey, { capture: true, signal: ac.signal });
      child.addEventListener("beforeunload", onBeforeUnload, { once: true, signal: ac.signal });
      entry.cleanups.push(() => ac.abort());
      secondaryWindows.set(name, entry);
      trackWindow(name, child);
      await nextTick();
      const el = entry.stageEl?.el;
      if (el) {
        const stageWidth = el.clientWidth || width;
        const stageHeight = el.clientHeight || height;
        const initialRects = winPlan
          ? scaleAreas(winPlan.rectangles as never, { width: winPlan.width, height: winPlan.height }, { width: stageWidth, height: stageHeight })
          : (rectangles as never);
        stage.controller.adopt(initialRects, { size: { width: stageWidth, height: stageHeight }, inferLinks: Boolean(inferLinks) });
        const observer = new child.ResizeObserver(() => stage.resize());
        observer.observe(el);
        entry.observer = observer;
      }
      child.wguiWindow?.show?.();
      return entry;
    } catch (failure: unknown) {
      if (!deps.isArranging() && !deps.isUnloading() && savedWin?.openWhenEmpty) {
        console.warn("window could not be opened", (failure as { message?: string })?.message);
        await removeRequestedWindow(name);
      }
      return null;
    } finally { openingWindows.delete(name); }
  }
  function closeSecondaryWindow(name: string, { fromCloseEvent = false } = {}): void {
    const entry = secondaryWindows.get(name);
    if (!entry) return;
    entry.observer?.disconnect();
    entry.cleanups.forEach((fn) => fn?.());
    entry.stage.stop();
    secondaryWindows.delete(name);
    deps.gaps.delete(name);
    if (trackedWindows.get(name) === entry.view) trackedWindows.delete(name);
    if (!deps.isArranging() && !deps.isUnloading()) {
      for (const panel of [...deps.openPanels.values()]) {
        if (deps.groups.get(panel.group)?.window === name) deps.closePanel(panel.id);
      }
      for (const group of [...deps.groups.values()]) {
        if (group.window === name) deps.groups.delete(group.id);
      }
      if (requestedWindow(name)) void removeRequestedWindow(name);
    }
    if (!fromCloseEvent && !entry.view.closed) {
      entry.view.removeEventListener("beforeunload", entry.onBeforeUnload);
      if (entry.view.wguiWindow?.close) entry.view.wguiWindow.close();
      else entry.view.close();
    }
  }

  const closeLayoutPopouts = (): Promise<void> => {
    for (const name of [...secondaryWindows.keys()]) closeSecondaryWindow(name);
    return Promise.resolve();
  };

  function openRequestedWindows(): void {
    const { windows, connected } = deps.state.value;
    for (const name of closingWindows) {
      if (!windows.some((entry) => entry.name === name)) closingWindows.delete(name);
    }
    if (deps.isArranging() || !deps.isComposed() || !connected || !deps.mainStageEl.value) return;
    for (const saved of windows) {
      if (saved.openWhenEmpty && !secondaryWindows.has(saved.name) && !openingWindows.has(saved.name) && !closingWindows.has(saved.name)) {
        void openSecondaryWindow(saved.name, { saved });
      }
    }
  }

  watch(() => deps.state.value.windows, (windows) => { applyWindowRequests(windows); openRequestedWindows(); });

  return {
    secondaryWindows, trackedWindows, stageForWindowName, allStages, viewForWindowName, nameOfWindow,
    stageElementForWindow, movingDivider, dimensions, isEmptyRequestedWindow, openSecondaryWindow,
    closeSecondaryWindow, closeLayoutPopouts, openRequestedWindows, restoreMainWindow, trackWindow,
  };
}
