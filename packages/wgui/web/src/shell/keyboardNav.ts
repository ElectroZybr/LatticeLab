import { nextTick, type Ref } from "vue";
import {
  findActivePanelElement,
  focusGroupHeader,
  focusPanelElement,
  focusWindowHeader,
  headerDirectionAction,
  headerEdgeOf,
  headerItemsOf,
  pickCyclicTarget,
  pickDirectionalTarget,
  stepWindowHeader,
  triggerPanelSearch,
  windowHeaderTarget,
} from "../panelFocus.js";
import { resetUiZoom, stepUiZoom } from "../theme.js";
import type { ShellGroup } from "./chrome.ts";

const DirectionOfVerb: Record<string, string> = {
  focus_left: "left",
  focus_right: "right",
  focus_up: "up",
  focus_down: "down",
};

interface NavTarget {
  id: string;
  kind: string;
  group?: ShellGroup;
  groupEl?: HTMLElement;
  element?: HTMLElement;
  rect: DOMRect;
}

export interface KeyboardNavDeps {
  mainWindow: string;
  ready: Ref<boolean>;
  groups: Map<string, ShellGroup>;
  groupEls: Map<string, HTMLElement>;
  activeGroupId: Ref<string | null>;
  targetRecency: Map<string, number>;
  nameOfWindow: (view: Window) => string | null;
  stageForWindowName: (name: string) => { snapshot: Readonly<Ref<{ areas: Array<{ group?: string | null; collapsed?: unknown }> }>> } | null;
  firstGroupIn: (windowName: string) => ShellGroup | null;
  isGroupCollapsed: (groupId: string) => boolean;
  selectPanel: (groupId: string, panelId: string) => void;
}

export function createKeyboardNav(deps: KeyboardNavDeps) {
  function collectWindowTargets(view: Window, { includeHeaders = false } = {}): NavTarget[] {
    const windowName = deps.nameOfWindow(view);
    const stage = windowName ? deps.stageForWindowName(windowName) : null;
    if (!stage) return [];
    const targets: NavTarget[] = [];
    for (const area of stage.snapshot.value.areas) {
      if (!area.group) continue;
      const group = deps.groups.get(area.group);
      const groupEl = deps.groupEls.get(area.group);
      if (!group || !groupEl || !group.panels.length) continue;
      const collapsed = Boolean(area.collapsed);
      if (includeHeaders) {
        const headerRect = groupEl.querySelector(".area-group-header")?.getBoundingClientRect();
        if (headerRect && headerRect.width > 1 && headerRect.height > 1) {
          targets.push({ id: `${group.id}:header`, kind: "header", group, groupEl, rect: headerRect });
        }
        if (!collapsed) {
          const contentRect = groupEl.querySelector(".area-group-content")?.getBoundingClientRect();
          if (contentRect && contentRect.width > 1 && contentRect.height > 1) {
            targets.push({ id: `${group.id}:content`, kind: "group", group, groupEl, rect: contentRect });
          }
        }
      } else {
        const rect = groupEl.getBoundingClientRect();
        if (rect.width > 1 && rect.height > 1) {
          targets.push({ id: group.id, kind: collapsed ? "header" : "group", group, groupEl, rect });
        }
      }
    }
    const sceneCanvas = view.document.querySelector<HTMLElement>(".background-layer .scene");
    if (sceneCanvas) {
      let bestRect: DOMRect | null = null;
      let bestArea = 0;
      for (const empty of view.document.querySelectorAll(".area-empty")) {
        const rect = empty.getBoundingClientRect();
        const area = rect.width * rect.height;
        if (rect.width > 1 && rect.height > 1 && area > bestArea) {
          bestArea = area;
          bestRect = rect;
        }
      }
      if (bestRect) targets.push({ id: "scene", kind: "scene", element: sceneCanvas, rect: bestRect });
    }
    return targets;
  }

  function currentFocusTargetId(view: Window, targets: NavTarget[], includeHeaders = false): string | null {
    const active = view.document.activeElement;
    if (active?.matches?.(".background-layer .scene")) return "scene";
    const groupEl = active?.closest?.(".area-group");
    if (groupEl) {
      if (includeHeaders) {
        const inHeader = Boolean(active?.closest(".area-group-header"));
        const preferred = targets.find((target) => target.groupEl === groupEl && target.kind === (inHeader ? "header" : "group"));
        const fallback = preferred ?? targets.find((target) => target.groupEl === groupEl);
        if (fallback) return fallback.id;
      } else {
        const matched = targets.find((target) => target.groupEl === groupEl);
        if (matched) return matched.id;
      }
    }
    const fallback = deps.activeGroupId.value;
    if (includeHeaders) {
      const matched = targets.find((target) => target.group?.id === fallback);
      return matched ? matched.id : null;
    }
    return fallback && targets.some((target) => target.id === fallback) ? fallback : null;
  }

  function handleNavVerb(verb: string, view: Window): boolean {
    if (verb === "ui_zoom_in") return stepUiZoom(1);
    if (verb === "ui_zoom_out") return stepUiZoom(-1);
    if (verb === "ui_zoom_reset") return resetUiZoom();
    if (!deps.ready.value) return false;
    const windowName = deps.nameOfWindow(view) ?? deps.mainWindow;
    const activeInView = () => {
      const current = deps.activeGroupId.value ? deps.groups.get(deps.activeGroupId.value) : null;
      return current && current.window === windowName ? current : deps.firstGroupIn(windowName);
    };
    if (verb === "focus_search") {
      const groupEl = view.document.activeElement?.closest(".area-group") ?? (activeInView() ? deps.groupEls.get(activeInView()!.id) : undefined);
      triggerPanelSearch(findActivePanelElement(view.document, groupEl));
      return true;
    }
    if (verb === "next_tab" || verb === "prev_tab") {
      const groupEl = view.document.activeElement?.closest<HTMLElement>(".area-group");
      const group = (groupEl?.dataset?.groupId && deps.groups.get(groupEl.dataset.groupId)) ?? activeInView();
      if (!group || group.panels.length < 2) return true;
      const inHeader = Boolean(view.document.activeElement?.closest(".area-group-header"));
      const step = verb === "next_tab" ? 1 : -1;
      const index = group.activePanel ? group.panels.indexOf(group.activePanel) : 0;
      const next = group.panels[(Math.max(0, index) + step + group.panels.length) % group.panels.length];
      if (next) deps.selectPanel(group.id, next);
      void nextTick(() =>
        inHeader
          ? focusGroupHeader(deps.groupEls.get(group.id), group.activePanel)
          : focusPanelElement(findActivePanelElement(view.document, deps.groupEls.get(group.id))),
      );
      return true;
    }
    const direction = DirectionOfVerb[verb];
    const active = view.document.activeElement;
    const header = direction ? view.document.querySelector("header.titlebar") : null;
    const windowHeader = windowHeaderTarget(header);
    if (header?.contains(active)) {
      if (!windowHeader?.current) return false;
      if (direction === "left" || direction === "right") { stepWindowHeader(windowHeader, direction); return true; }
    }
    if (direction) {
      const headerGroupEl = active?.closest(".area-group-header")?.closest<HTMLElement>(".area-group");
      const headerGroupId = headerGroupEl?.dataset?.groupId;
      const headerGroup = headerGroupId ? deps.groups.get(headerGroupId) : null;
      if (headerGroup && headerGroupEl) {
        const action = headerDirectionAction(headerEdgeOf(headerGroupEl), direction);
        if (action === "prev" || action === "next") {
          const items = headerItemsOf(headerGroupEl) as HTMLElement[];
          const current = active?.closest<HTMLElement>(".panel-tab, .header-action") ?? null;
          const index = current ? items.indexOf(current) : -1;
          const nextIndex = index + (action === "next" ? 1 : -1);
          if (index >= 0 && nextIndex >= 0 && nextIndex < items.length) {
            items[nextIndex]!.focus({ preventScroll: true });
            return true;
          }
        } else if (action === "enter" && !deps.isGroupCollapsed(headerGroup.id)) {
          focusPanelElement(findActivePanelElement(view.document, headerGroupEl));
          return true;
        }
      }
    }
    const includeHeaders = Boolean(direction);
    const targets = collectWindowTargets(view, { includeHeaders });
    if (windowHeader && (direction === "up" || windowHeader.current)) targets.push(windowHeader);
    const currentId = windowHeader?.current ? windowHeader.id : currentFocusTargetId(view, targets, includeHeaders);
    const target = direction
      ? pickDirectionalTarget(targets, currentId, direction, { recency: deps.targetRecency })
      : pickCyclicTarget(targets, currentId, verb === "focus_next_panel" ? 1 : -1);
    if (!target) return true;
    if (target.kind === "window-header") {
      const source = targets.find(({ id }) => id === currentId);
      const focused = source?.groupEl?.contains(active) && active?.getBoundingClientRect();
      focusWindowHeader(target, focused && focused.width ? focused : source?.rect);
      return true;
    }
    if (target.kind === "scene") { target.element.focus({ preventScroll: true }); return true; }
    deps.activeGroupId.value = target.group.id;
    if (target.kind === "header") { void nextTick(() => focusGroupHeader(target.groupEl, target.group.activePanel)); return true; }
    void nextTick(() => focusPanelElement(findActivePanelElement(view.document, target.groupEl)));
    return true;
  }

  return { handleNavVerb };
}
