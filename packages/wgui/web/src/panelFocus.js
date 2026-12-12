import { onBeforeUnmount, watch } from "vue";

const RowTolerance = 8;
const EdgeTolerance = 8;
const MajorOverlapRatio = 0.25;
const FocusableSelector = [
  "button:not(:disabled)",
  'input:not(:disabled):not([type="hidden"])',
  "select:not(:disabled)",
  "textarea:not(:disabled)",
  '[tabindex]:not([tabindex="-1"])',
].join(", ");
const SearchSelector = 'input[type="search"], input.filter';

const panelHandlers = new WeakMap();
const lastFocused = new WeakMap();

function readingCompare(a, b) {
  if (Math.abs(a.rect.top - b.rect.top) > RowTolerance) return a.rect.top - b.rect.top;
  return a.rect.left - b.rect.left;
}

function centerOf(rect) {
  return { x: (rect.left + rect.right) / 2, y: (rect.top + rect.bottom) / 2 };
}

function inDirection(cur, cand, direction) {
  const curC = centerOf(cur);
  const candC = centerOf(cand);
  if (direction === "right") return candC.x > curC.x + 1 && cand.left >= cur.left + 1;
  if (direction === "left") return candC.x < curC.x - 1 && cand.right <= cur.right - 1;
  if (direction === "down") return candC.y > curC.y + 1 && cand.top >= cur.top + 1;
  if (direction === "up") return candC.y < curC.y - 1 && cand.bottom <= cur.bottom - 1;
  return false;
}

function scoreCandidate(cur, cand, direction) {
  const horizontal = direction === "left" || direction === "right";
  const aStart = horizontal ? cur.top : cur.left;
  const aEnd = horizontal ? cur.bottom : cur.right;
  const bStart = horizontal ? cand.top : cand.left;
  const bEnd = horizontal ? cand.bottom : cand.right;
  const overlap = Math.max(0, Math.min(aEnd, bEnd) - Math.max(aStart, bStart));

  let primary = 0;
  if (direction === "right") primary = Math.max(0, cand.left - cur.right);
  else if (direction === "left") primary = Math.max(0, cur.left - cand.right);
  else if (direction === "down") primary = Math.max(0, cand.top - cur.bottom);
  else primary = Math.max(0, cur.top - cand.bottom);

  const curSpan = Math.max(1, aEnd - aStart);
  const candSpan = Math.max(1, bEnd - bStart);
  const overlapRatio = overlap / Math.min(curSpan, candSpan);
  const overlapTier = overlap <= 0 ? 2 : (overlapRatio >= MajorOverlapRatio ? 0 : 1);
  const perpStart = horizontal ? cand.top : cand.left;
  const secondary = overlap > 0 ? 0 : Math.min(Math.abs(bStart - aEnd), Math.abs(aStart - bEnd));
  const curC = centerOf(cur);
  const candC = centerOf(cand);
  const centerDelta = Math.abs((horizontal ? candC.y : candC.x) - (horizontal ? curC.y : curC.x));
  return {
    overlapTier,
    primary,
    perpStart,
    distance: primary + secondary * 2 + centerDelta * 0.01,
  };
}

function comparePeerCandidates(a, b, recency) {
  const recencyA = recency?.get?.(a.candidate.id) ?? 0;
  const recencyB = recency?.get?.(b.candidate.id) ?? 0;
  if (recencyA !== recencyB) return recencyB - recencyA;
  const headerA = a.candidate.kind === "header" ? 1 : 0;
  const headerB = b.candidate.kind === "header" ? 1 : 0;
  if (headerA !== headerB) return headerA - headerB;
  if (Math.abs(a.score.perpStart - b.score.perpStart) > EdgeTolerance) return a.score.perpStart - b.score.perpStart;
  return a.score.primary - b.score.primary;
}

export function pickDirectionalTarget(targets, currentId, direction, options = {}) {
  const valid = (targets ?? []).filter((t) => t?.rect && t.rect.width > 0 && t.rect.height > 0);
  if (!valid.length) return null;
  const current = currentId !== null && currentId !== undefined ? valid.find((t) => t.id === currentId) : null;
  if (!current) return [...valid].sort(readingCompare)[0];

  const entries = [];
  for (const candidate of valid) {
    if (candidate.id === current.id || !inDirection(current.rect, candidate.rect, direction)) continue;
    entries.push({ candidate, score: scoreCandidate(current.rect, candidate.rect, direction) });
  }
  if (!entries.length) return null;

  const bestTier = Math.min(...entries.map((entry) => entry.score.overlapTier));
  const tierEntries = entries.filter((entry) => entry.score.overlapTier === bestTier);
  if (bestTier === 2) {
    let best = tierEntries[0];
    for (const entry of tierEntries) {
      if (entry.score.distance < best.score.distance) best = entry;
    }
    return best.candidate;
  }

  const minPrimary = Math.min(...tierEntries.map((entry) => entry.score.primary));
  const peers = tierEntries.filter((entry) => entry.score.primary <= minPrimary + EdgeTolerance);
  let best = peers[0];
  for (const entry of peers.slice(1)) {
    if (comparePeerCandidates(entry, best, options.recency) < 0) best = entry;
  }
  return best.candidate;
}

export function pickCyclicTarget(targets, currentId, step = 1) {
  const valid = (targets ?? []).filter((t) => t?.rect && t.rect.width > 0 && t.rect.height > 0);
  if (!valid.length) return null;
  const sorted = [...valid].sort(readingCompare);
  const index = sorted.findIndex((t) => t.id === currentId);
  if (index < 0) return step >= 0 ? sorted[0] : sorted.at(-1);
  const delta = step >= 0 ? 1 : -1;
  return sorted[(index + delta + sorted.length) % sorted.length];
}

export function usePanelFocus(rootRef, handlers = {}) {
  let boundPanel = null;
  const stop = watch(
    rootRef,
    (el) => {
      if (boundPanel && panelHandlers.get(boundPanel) === handlers) panelHandlers.delete(boundPanel);
      boundPanel = el?.closest?.(".wgui-panel") ?? null;
      if (boundPanel) {
        panelHandlers.set(boundPanel, handlers);
        if (boundPanel.ownerDocument?.activeElement === boundPanel) focusPanelElement(boundPanel);
      }
    },
    { immediate: true, flush: "post" },
  );
  onBeforeUnmount(() => {
    stop();
    if (boundPanel && panelHandlers.get(boundPanel) === handlers) panelHandlers.delete(boundPanel);
    boundPanel = null;
  });
}

export function rememberPanelFocus(element) {
  const panelEl = element?.closest?.(".wgui-panel");
  if (panelEl && element !== panelEl) lastFocused.set(panelEl, element);
}

function isFocusableVisible(el, root) {
  return Boolean(el && el.isConnected && root.contains(el) && el.offsetParent !== null && !el.disabled);
}

export function focusPanelElement(panelEl) {
  if (!panelEl) return false;
  const handlers = panelHandlers.get(panelEl);
  if (handlers?.focus?.()) return true;
  const saved = lastFocused.get(panelEl);
  if (isFocusableVisible(saved, panelEl)) {
    saved.focus({ preventScroll: true });
    return true;
  }
  for (const candidate of panelEl.querySelectorAll(FocusableSelector)) {
    if (isFocusableVisible(candidate, panelEl)) {
      candidate.focus({ preventScroll: true });
      return true;
    }
  }
  panelEl.focus({ preventScroll: true });
  return true;
}

export function triggerPanelSearch(panelEl) {
  if (!panelEl) return false;
  const handlers = panelHandlers.get(panelEl);
  if (handlers?.search) return Boolean(handlers.search());
  const input = panelEl.querySelector(SearchSelector);
  if (!input || input.disabled) return false;
  input.focus({ preventScroll: true });
  input.select?.();
  return true;
}

export function findActivePanelElement(doc, activeGroupEl) {
  return doc?.activeElement?.closest?.(".wgui-panel") ?? activeGroupEl?.querySelector?.('.wgui-panel[data-active="true"], .wgui-panel') ?? null;
}

function controlTargets(container, selector) {
  const targets = [];
  for (const el of container.querySelectorAll(selector)) {
    if (!isFocusableVisible(el, container)) continue;
    const rect = el.getBoundingClientRect();
    if (rect.width > 0 && rect.height > 0) targets.push({ id: el, el, rect });
  }
  return targets;
}

export function moveFocusWithin(container, currentEl, direction, selector = FocusableSelector) {
  if (!container || !currentEl) return false;
  const targets = controlTargets(container, selector);
  const current = targets.some((item) => item.el === currentEl) ? currentEl : null;
  const next = pickDirectionalTarget(targets, current, direction);
  if (!next) return false;
  next.el.focus({ preventScroll: true });
  next.el.scrollIntoView?.({ block: "nearest", inline: "nearest" });
  return true;
}

export function windowHeaderTarget(header) {
  if (!header) return null;
  const controls = controlTargets(header, `${FocusableSelector}, a[href]`).filter(({ el }) =>
    el.tabIndex >= 0 && !el.closest('.titlebar-menu-list, [role="listbox"], [inert]') &&
    el.checkVisibility({ visibilityProperty: true }),
  );
  if (!controls.length) return null;
  const active = header.ownerDocument.activeElement;
  const current = controls.find(({ el }) => el.contains(active));
  return { id: "window-header", kind: "window-header", rect: current?.rect ?? header.getBoundingClientRect(), controls, current };
}

export function focusWindowHeader(target, origin) {
  const x = centerOf(origin ?? target.rect).x;
  const nearest = target.controls.reduce((best, control) =>
    Math.abs(centerOf(control.rect).x - x) < Math.abs(centerOf(best.rect).x - x) ? control : best,
  );
  nearest.el.focus({ preventScroll: true });
}

export function stepWindowHeader(target, direction) {
  if (!target?.current) return false;
  const next = pickDirectionalTarget(target.controls, target.current.id, direction);
  if (!next) return false;
  next.el.focus({ preventScroll: true });
  return true;
}

export function headerEdgeOf(groupEl) {
  const classes = groupEl?.classList;
  if (!classes) return "top";
  if (classes.contains("tabs-edge-left")) return "left";
  if (classes.contains("tabs-edge-right")) return "right";
  if (classes.contains("tabs-edge-bottom")) return "bottom";
  return "top";
}

const KeyDirections = {
  ArrowLeft: "left",
  ArrowRight: "right",
  ArrowUp: "up",
  ArrowDown: "down",
};

export function headerDirectionAction(edge, direction) {
  if (edge === "left" || edge === "right") {
    if (direction === "up") return "prev";
    if (direction === "down") return "next";
    if ((edge === "left" && direction === "right") || (edge === "right" && direction === "left")) return "enter";
    return null;
  }
  if (direction === "left") return "prev";
  if (direction === "right") return "next";
  if ((edge === "top" && direction === "down") || (edge === "bottom" && direction === "up")) return "enter";
  return null;
}

export function headerNavigationAction(edge, key) {
  if (key === "Home") return "first";
  if (key === "End") return "last";
  const direction = KeyDirections[key];
  return direction ? headerDirectionAction(edge, direction) : null;
}

export function headerItemsOf(groupEl) {
  if (!groupEl) return [];
  return [...groupEl.querySelectorAll(".area-group-header .panel-tab, .area-group-header .header-action")]
    .filter((el) => el.isConnected && el.offsetParent !== null && !el.disabled);
}

/**
 * @param {Element | null | undefined} groupEl
 * @param {string | null} [activePanelId]
 */
export function focusGroupHeader(groupEl, activePanelId = null) {
  if (!groupEl) return false;
  const items = headerItemsOf(groupEl);
  const preferred = activePanelId ? items.find((el) => el.dataset?.panelId === activePanelId) : null;
  const target = preferred ?? items[0];
  if (!target) return false;
  target.focus({ preventScroll: true });
  return true;
}

export function resolveHistoryStack(target, registeredPanels = {}) {
  if (!target?.closest) return null;
  if (target.closest(".titlebar, [data-wgui-titlebar-item], .titlebar-menu-list, .wgui-context-menu")) return null;
  if (target.closest(".area-sash, .area-corner, .area-divider, .area-group-header")) return "layout";
  const panel = target.closest(".wgui-panel, .floating-panel");
  if (panel) {
    const kind = panel.dataset?.wguiPanel ?? "";
    return registeredPanels[kind]?.historyStack || "default";
  }
  if (target.closest(".background-layer .scene")) return "scene";
  if (target.closest(".stage")) return "layout";
  return null;
}
