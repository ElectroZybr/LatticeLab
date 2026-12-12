import type { ShallowRef } from "vue";
import type { createStage, StageSnapshot } from "../../packages/panes/src/stage.ts";
import { panels } from "../registry.js";
import type { ShellGroup, ShellPanel } from "./chrome.ts";

export type { ShellGroup, ShellPanel };
export type StageController = ReturnType<typeof createStage>;
export interface PanelRegistryEntry {
  kind: string;
  group?: string;
  underlay?: boolean;
  packageName?: string;
  view?: unknown;
}
export const panelCatalog = panels as Record<string, PanelRegistryEntry>;

export interface StageBinding {
  controller: StageController;
  snapshot: ShallowRef<StageSnapshot>;
  stop: () => void;
  resize: () => void;
}

export interface NativeWindowBridge {
  setName?: (name: string) => void;
  restore?: (geometry: Record<string, unknown>) => void;
  show?: () => void;
  close?: () => void;
  minimize?: () => void;
  maximize?: () => void;
  onState?: (cb: (state: { revision: number; x: number; y: number; width: number; height: number; state: string }) => void) => void;
}

export type WguiWindow = Window & typeof globalThis & { wguiWindow?: NativeWindowBridge };

export interface SavedWindowEntry {
  name: string;
  position?: number[];
  placed?: boolean;
  size?: number[];
  state?: string;
  openWhenEmpty?: boolean;
  geometryRequest?: { revision: number; values: SavedWindowEntry };
}

export interface SecondaryWindowEntry {
  name: string;
  view: WguiWindow;
  stage: StageBinding;
  stageEl: { el: HTMLElement | null } | null;
  observer: ResizeObserver | null;
  cleanups: Array<(() => void) | undefined>;
  onBeforeUnload: () => void;
}

export interface LayoutStateSlice {
  layout: { revision?: number; windows?: Array<{ name: string; rects?: Array<{ group: string }> }> } | null;
  layoutEdits: number;
  layoutStructureEdit: number;
  windows: SavedWindowEntry[];
  panels: Array<{ name: string; kind: string; group?: string }>;
  groups: Array<{
    name: string;
    window: string;
    active?: string;
    left: number;
    top: number;
    right: number;
    bottom: number;
    tabs?: string;
    edge?: string;
    collapsed?: Record<string, unknown>;
    links?: Record<string, string>;
  }>;
}

export function nativeWindowGeometry({ position, placed = true, size, state: winState }: Partial<SavedWindowEntry> = {}) {
  const [x, y] = position ?? [];
  const [width, height] = size ?? [];
  return {
    ...(placed && Number.isFinite(x) && Number.isFinite(y) ? { x, y } : {}),
    ...(width && height && width > 0 && height > 0 ? { width, height } : {}),
    ...(winState ? { state: winState } : {}),
  };
}

export function restoreMainWindow(saved: SavedWindowEntry | undefined, resizeWaitMs: number): Promise<void> {
  const win = window as WguiWindow;
  const geometry = nativeWindowGeometry(saved);
  win.wguiWindow?.restore?.(geometry);
  const resized = geometry.width && (geometry.width !== window.innerWidth || geometry.height !== window.innerHeight);
  if (!win.wguiWindow || !(resized || (geometry.state && geometry.state !== "normal"))) return Promise.resolve();
  return new Promise((resolve) => {
    window.addEventListener("resize", () => resolve(), { once: true });
    setTimeout(resolve, resizeWaitMs);
  });
}

export function applyWindowCommand(
  target: WguiWindow | null | undefined,
  command: string,
): void {
  if (!target) return;
  if (command === "minimize") target.wguiWindow?.minimize?.();
  else if (command === "maximize") target.wguiWindow?.maximize?.();
  else if (command === "close") (target.wguiWindow?.close ? target.wguiWindow : target).close?.();
}

export function waitForWindowLoad(child: Window, popoutUrl: string): Promise<void> {
  if (child.location.href === popoutUrl && child.document.readyState === "complete") return Promise.resolve();
  return new Promise((resolve) => child.addEventListener("load", () => resolve(), { once: true }));
}

export function copyNonThemeStyles(fromDoc: Document, toDoc: Document): void {
  const prefix = `${location.origin}/styles/`;
  for (const node of fromDoc.head.querySelectorAll('style:not([data-wgui-fonts]), link[rel="stylesheet"]')) {
    if (node.tagName === "LINK" && (node as HTMLLinkElement).href?.startsWith(prefix)) continue;
    const copy = toDoc.createElement(node.tagName);
    if (node.tagName === "LINK") {
      (copy as HTMLLinkElement).rel = "stylesheet";
      (copy as HTMLLinkElement).href = (node as HTMLLinkElement).href;
    } else {
      copy.textContent = node.textContent;
    }
    toDoc.head.append(copy);
  }
}
