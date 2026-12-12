import { nextTick, watch, type Ref, type ShallowRef } from "vue";
import { client } from "../client.js";
import { isContextMenuOpen, isEditableElement } from "../controls/contextMenu.js";
import {
  findActivePanelElement,
  focusGroupHeader,
  focusPanelElement,
  headerEdgeOf,
  headerItemsOf,
  headerNavigationAction,
  rememberPanelFocus,
  resolveHistoryStack,
} from "../panelFocus.js";
import { panels } from "../registry.js";
import type { ShellGroup } from "./chrome.ts";

interface FocusHistoryState {
  connected: boolean;
  nodes?: Array<{ id: number; depth: number; retiring?: boolean; type: string; name: string }>;
}

export interface FocusHistoryDeps {
  state: Readonly<ShallowRef<FocusHistoryState>>;
  groups: Map<string, ShellGroup>;
  groupEls: Map<string, HTMLElement>;
  activeGroupId: Ref<string | null>;
  isGroupCollapsed: (groupId: string) => boolean;
  toggleGroupFold: (groupId: string, wasSelected: boolean) => Promise<boolean>;
  selectPanel: (groupId: string, panelId: string) => void;
  closePanel: (panelId: string) => void;
}

export function createFocusHistory(deps: FocusHistoryDeps) {
  let focusSeq = 0;
  let lastHistoryStack: string | null = null;
  let historySelectCache: { nodeId: number; actionId: number } | null = null;
  const targetRecency = new Map<string, number>();

  const recordTargetFocus = (id: string | null | undefined): void => {
    if (id) targetRecency.set(id, ++focusSeq);
  };

  watch(() => deps.state.value.connected, (connected) => {
    if (!connected) {
      lastHistoryStack = null;
      historySelectCache = null;
    }
  });

  function resolveHistoryNode() {
    return deps.state.value.nodes?.find((n) => n.depth === 1 && !n.retiring && (n.type === "History" || n.name === "History")) ?? null;
  }

  function syncHistoryStack(target: EventTarget | null): void {
    if (!deps.state.value.connected) return;
    const stack = resolveHistoryStack(target as Element | null, panels);
    if (!stack || stack === lastHistoryStack) return;
    lastHistoryStack = stack;
    const historyNode = resolveHistoryNode();
    if (!historyNode) {
      historySelectCache = null;
      return;
    }
    if (historySelectCache?.nodeId === historyNode.id) {
      client.sdk.invoke(historySelectCache.actionId, [stack]).catch(() => { historySelectCache = null; });
      return;
    }
    client.sdk.node(historyNode.id)
      .then(({ exports }) => {
        const action = exports.find((entry) => entry.kind === "action" && entry.name === "select");
        if (!action) return;
        historySelectCache = { nodeId: historyNode.id, actionId: action.id };
        if (deps.state.value.connected && lastHistoryStack === stack) {
          return client.sdk.invoke(action.id, [stack]);
        }
      })
      .catch(() => {});
  }

  function watchWindowFocus(view: Window): () => void {
    const doc = view.document;
    doc.documentElement.dataset.inputMode = "pointer";
    let lastPointer: { x: number; y: number } | null = null;
    const setInputMode = (mode: string) => {
      if (doc.documentElement.dataset.inputMode !== mode) doc.documentElement.dataset.inputMode = mode;
    };
    const onPointerMove = (event: PointerEvent) => {
      if (!lastPointer) {
        lastPointer = { x: event.clientX, y: event.clientY };
        if (doc.documentElement.dataset.inputMode !== "keyboard") setInputMode("pointer");
        return;
      }
      if (Math.hypot(event.clientX - lastPointer.x, event.clientY - lastPointer.y) < 3) return;
      lastPointer = { x: event.clientX, y: event.clientY };
      setInputMode("pointer");
    };
    const onPointerDown = (event: PointerEvent) => {
      lastPointer = { x: event.clientX, y: event.clientY };
      setInputMode("pointer");
      syncHistoryStack(event.target);
    };
    const onKeyDownCapture = (event: KeyboardEvent) => {
      if (["Shift", "Control", "Alt", "Meta"].includes(event.key)) return;
      setInputMode("keyboard");
    };
    const onFocusIn = (event: FocusEvent) => {
      const target = event.target as HTMLElement | null;
      rememberPanelFocus(target);
      syncHistoryStack(target);
      const groupEl = target?.closest<HTMLElement>(".area-group") ?? null;
      const inHeader = Boolean(target?.closest(".area-group-header"));
      const isScene = Boolean(target?.matches(".background-layer .scene"));
      const groupId = groupEl?.dataset?.groupId;
      if (groupId && deps.groups.has(groupId)) {
        recordTargetFocus(`${groupId}:${inHeader ? "header" : "content"}`);
        deps.activeGroupId.value = groupId;
      } else if (isScene) {
        recordTargetFocus("scene");
      }
    };
    const enterGroupContent = async (groupId: string) => {
      if (!deps.groups.has(groupId)) return;
      if (deps.isGroupCollapsed(groupId)) await deps.toggleGroupFold(groupId, false);
      await nextTick();
      focusPanelElement(findActivePanelElement(view.document, deps.groupEls.get(groupId)));
    };
    const onKeydown = async (event: KeyboardEvent) => {
      const target = event.target as HTMLElement | null;
      if (!target || event.altKey || event.ctrlKey || event.metaKey || isContextMenuOpen(view)) return;
      const groupEl = target.closest<HTMLElement>(".area-group");
      const groupId = groupEl?.dataset?.groupId;
      const group = groupId ? deps.groups.get(groupId) : null;
      if (!groupEl || !group) return;

      if (target.closest(".area-group-header")) {
        const action = headerNavigationAction(headerEdgeOf(groupEl), event.key);
        if (action) {
          event.preventDefault();
          event.stopPropagation();
          if (action === "enter") {
            const tab = target.closest<HTMLElement>(".panel-tab");
            const panelId = tab?.dataset?.panelId;
            if (panelId && group.panels.includes(panelId) && group.activePanel !== panelId) deps.selectPanel(group.id, panelId);
            await enterGroupContent(group.id);
            return;
          }
          const items = headerItemsOf(groupEl) as HTMLElement[];
          if (!items.length) return;
          const current = target.closest<HTMLElement>(".panel-tab, .header-action");
          const index = current ? items.indexOf(current) : -1;
          const nextIndex = action === "first" ? 0
            : action === "last" ? items.length - 1
            : ((index < 0 ? 0 : index) + (action === "next" ? 1 : -1) + items.length) % items.length;
          items[nextIndex]?.focus({ preventScroll: true });
          return;
        }
        const tab = target.closest<HTMLElement>(".panel-tab");
        const panelId = tab?.dataset?.panelId;
        if (!panelId || !group.panels.includes(panelId)) return;
        if (event.key === "Enter") {
          event.preventDefault(); event.stopPropagation();
          if (group.activePanel !== panelId) deps.selectPanel(group.id, panelId);
          await enterGroupContent(group.id);
        } else if (event.key === " ") {
          event.preventDefault(); event.stopPropagation();
          const wasSelected = group.activePanel === panelId;
          const collapsed = deps.isGroupCollapsed(group.id);
          if (!wasSelected) {
            deps.selectPanel(group.id, panelId);
            if (collapsed) await deps.toggleGroupFold(group.id, false);
          } else {
            await deps.toggleGroupFold(group.id, true);
          }
          void nextTick(() => focusGroupHeader(deps.groupEls.get(group.id), group.activePanel));
        } else if (event.key === "Delete" || event.key === "Backspace") {
          event.preventDefault(); event.stopPropagation();
          deps.closePanel(panelId);
          void nextTick(() => focusGroupHeader(deps.groupEls.get(group.id), group.activePanel));
        }
        return;
      }

      if (target.closest(".wgui-panel") && event.key === "Escape" && !event.defaultPrevented && !isEditableElement(target)) {
        if (focusGroupHeader(deps.groupEls.get(group.id), group.activePanel)) {
          event.preventDefault();
          event.stopPropagation();
        }
      }
    };
    doc.addEventListener("pointermove", onPointerMove, { passive: true });
    doc.addEventListener("pointerdown", onPointerDown, true);
    doc.addEventListener("keydown", onKeyDownCapture, true);
    doc.addEventListener("focusin", onFocusIn);
    doc.addEventListener("keydown", onKeydown);
    return () => {
      doc.removeEventListener("pointermove", onPointerMove);
      doc.removeEventListener("pointerdown", onPointerDown, true);
      doc.removeEventListener("keydown", onKeyDownCapture, true);
      doc.removeEventListener("focusin", onFocusIn);
      doc.removeEventListener("keydown", onKeydown);
    };
  }

  return { targetRecency, watchWindowFocus };
}
