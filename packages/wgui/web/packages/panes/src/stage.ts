import { drag, fitAreas, grabAt, linesOf, panelsOf, removeArea, snap, splitArea, tearsOf, withEmpties } from "./areas.ts";
import type { Area, Axis, CollapseState, Grab, Side, Size, TabEdge } from "./areas.ts";
import { areaSides, inferAreaLinks, sideOf, sideSource, updateAreaLinks } from "./links.ts";

const GapMinimum = 40;
const SlideMs = 200;
const easeOut = (progress: number): number => 1 - (1 - progress) ** 3;

export type DropZone = Side | "center";

export interface HeldSash {
  axis: Axis | "corner";
  pos: number;
  at: number;
}

export interface Corner {
  x: Grab;
  y: Grab;
}

export interface FoldPlanEntry {
  group: string;
  collapsed?: CollapseState;
  tabs?: string;
  edge?: TabEdge;
}

export interface FoldBoundaryBranch {
  threshold: number;
  position: number;
  groups: FoldPlanEntry[];
}

export interface FoldBoundaryResult {
  increasing?: FoldBoundaryBranch;
  decreasing?: FoldBoundaryBranch;
}

export interface GroupStyle {
  tabs: string;
  edge?: TabEdge;
  collapsed?: CollapseState;
}

export interface GroupRectangle {
  id: string;
  x: number;
  y: number;
  w: number;
  h: number;
  collapsed?: CollapseState;
  links?: Partial<Record<Side, string>>;
  tabs?: string;
  edge?: TabEdge;
}

export interface NormalizedGeometry {
  id: string;
  left: number;
  top: number;
  right: number;
  bottom: number;
  links: Partial<Record<Side, string>> | undefined;
  collapsed: CollapseState | undefined;
}

export interface SlideMeta {
  axis: Axis;
  trailing: boolean;
  contentSize: number;
}

export interface StageSnapshot {
  areas: Area[];
  visibleAreas: Area[];
  lines: Grab[];
  sashes: Grab[];
  dividers: Grab[];
  corners: Corner[];
  empties: Area[];
  held: HeldSash | null;
  tearing: boolean;
  hovered: string | null;
  sliding: ReadonlySet<string>;
  slidingMeta: ReadonlyMap<string, SlideMeta>;
  size: Size;
  busy: boolean;
}

export interface StageOptions {
  minimumWidth?: number;
  minimumHeight?: number;
  snapReach?: () => number;
  getStyle?: (groupId: string) => GroupStyle | undefined;
  requestFold?: (op: "foldBoundary" | "toggleFold", fields: Record<string, unknown>) => Promise<unknown>;
  onFoldPreview?: (folds: FoldPlanEntry[]) => void;
  onChange?: (options?: { immediate?: boolean }) => void;
}

// Timed on the window that shows the movement: a timer of the main one stops while that window is minimized.
export function tween(view: Window | null | undefined, frame: (eased: number) => void, done?: () => void): () => void {
  if (!view?.requestAnimationFrame || !view?.performance) {
    frame(1);
    done?.();
    return () => {};
  }
  const duration = view.matchMedia?.("(prefers-reduced-motion: reduce)").matches ? 0 : SlideMs;
  const started = view.performance.now();
  let pending = 0;
  const step = () => {
    const progress = duration ? Math.min((view.performance.now() - started) / duration, 1) : 1;
    frame(easeOut(progress));
    if (progress < 1) {
      pending = view.requestAnimationFrame(step);
      return;
    }
    done?.();
  };
  pending = view.requestAnimationFrame(step);
  return () => view.cancelAnimationFrame(pending);
}

export function computeDropZone(rect: { left: number; top: number; width: number; height: number }, clientX: number, clientY: number): DropZone {
  const x = (clientX - rect.left) / Math.max(rect.width, 1);
  const y = (clientY - rect.top) / Math.max(rect.height, 1);
  const edges: Array<[Side, number]> = [
    ["left", x],
    ["right", 1 - x],
    ["top", y],
    ["bottom", 1 - y],
  ];
  const [nearest, dist] = edges.sort((a, b) => a[1] - b[1])[0]!;
  return dist < 0.25 ? nearest : "center";
}

export function sashKey(sash: Grab): string {
  return `${sash.axis}|${sash.edges.map(({ id, trailing }) => `${id}:${trailing}`).join(",")}`;
}

export function createStage(options: StageOptions = {}) {
  const minW = options.minimumWidth ?? 160;
  const minH = options.minimumHeight ?? 100;
  const snapReach = options.snapReach ?? (() => 0);
  const listeners = new Set<() => void>();

  let areas: Area[] = [];
  let animatedAreas: Area[] | null = null;
  let sliding = new Set<string>();
  let slidingMeta = new Map<string, SlideMeta>();
  let size: Size = { width: 0, height: 0 };
  let basis: { areas: Area[]; size: Size } | null = null;
  let tearing = false;
  let held: HeldSash | null = null;
  let hovered: string | null = null;
  let busy = false;
  let cancelTween: (() => void) | undefined;
  let stopAnimation: (() => void) | undefined;
  let nextArea = 1;
  let snapshot: StageSnapshot | null = null;

  const newId = () => `area-${nextArea++}`;
  const rigid = (area: Area, axis: Axis): boolean => area.collapsed?.axis === axis;
  const minimum = (area: Area, axis: Axis): number => (area.group === null ? 0 : axis === "x" ? minW : minH);
  const source = (edge: { id: string; trailing: boolean }, axis: Axis): string => {
    const area = areas.find((item) => item.id === edge.id);
    return sideSource(area, axis, edge.trailing);
  };
  const visibleAreas = (): Area[] => animatedAreas ?? areas;
  const settle = (next: readonly Area[]): Area[] => withEmpties(next, size, newId);
  const named = (next: readonly Area[]): Area[] =>
    next.map((area) => (area.group === null ? area : { ...area, name: area.name ?? area.group }));
  const remember = () => {
    basis = { areas, size };
  };

  function computeSnapshot(): StageSnapshot {
    const current = visibleAreas();
    const lines = linesOf(current, size, { rigid, source });
    const sashes = tearing ? tearsOf(current, size, { rigid }) : lines;
    const dividers = linesOf(current, size);
    const across = lines.filter((line) => line.axis === "x");
    const along = lines.filter((line) => line.axis === "y");
    const cornerMap = new Map<string, Corner>();
    for (const x of across) {
      for (const y of along) {
        if (y.pos >= x.start && y.pos <= x.end && x.pos >= y.start && x.pos <= y.end) {
          cornerMap.set(`${x.pos},${y.pos}`, { x, y });
        }
      }
    }
    return {
      areas,
      visibleAreas: current,
      lines,
      sashes,
      dividers,
      corners: [...cornerMap.values()],
      empties: current.filter((area) => area.group === null),
      held,
      tearing,
      hovered,
      sliding,
      slidingMeta,
      size,
      busy,
    };
  }

  function emit(): void {
    snapshot = computeSnapshot();
    for (const listener of listeners) listener();
  }

  function getSnapshot(): StageSnapshot {
    if (!snapshot) snapshot = computeSnapshot();
    return snapshot;
  }

  function subscribe(listener: () => void): () => void {
    listeners.add(listener);
    return () => listeners.delete(listener);
  }

  function isHeld(sash: Grab): boolean {
    if (!held) return false;
    const holds = (item: Grab) =>
      held !== null && held.axis === item.axis && held.pos === item.pos && held.at >= item.start && held.at <= item.end;
    if (!holds(sash)) return false;
    const currentSashes = getSnapshot().sashes;
    return !currentSashes.some((other) => other !== sash && holds(other) && other.end - other.start < sash.end - sash.start);
  }

  function animatePlacement(from: readonly Area[], view: Window | null | undefined, slidingIds: string[], done?: () => void): void {
    cancelTween?.();
    cancelTween = undefined;
    stopAnimation = undefined;
    const previous = new Map(from.map((area) => [area.id, area]));
    const between = (a: number, b: number, eased: number) => Math.round(a + (b - a) * eased);
    sliding = new Set(slidingIds);
    slidingMeta = new Map();
    for (const groupId of slidingIds) {
      const target = panelsOf(areas).find((area) => area.group === groupId);
      const start = target ? previous.get(target.id) : undefined;
      if (!target || !start) continue;
      const fold = target.collapsed ?? start.collapsed;
      const axis: Axis = fold?.axis ?? (Math.abs(target.w - start.w) >= Math.abs(target.h - start.h) ? "x" : "y");
      const trailing = fold?.trailing ?? (axis === "x" ? target.x === start.x : target.y === start.y);
      const startSpan = axis === "x" ? start.w : start.h;
      const targetSpan = axis === "x" ? target.w : target.h;
      const expanded = Math.max(startSpan, targetSpan, Math.round(fold?.size ?? 0));
      const strip = Math.min(startSpan, targetSpan);
      slidingMeta.set(groupId, { axis, trailing, contentSize: Math.max(0, expanded - strip) });
    }
    const finish = () => {
      cancelTween = undefined;
      stopAnimation = undefined;
      animatedAreas = null;
      sliding = new Set();
      slidingMeta = new Map();
      done?.();
      emit();
    };
    animatedAreas = [...from];
    emit();
    const cancel = tween(
      view,
      (eased) => {
        animatedAreas = settle(
          panelsOf(areas).map((area) => {
            const start = previous.get(area.id);
            if (!start) return area;
            const x = between(start.x, area.x, eased);
            const y = between(start.y, area.y, eased);
            const right = between(start.x + start.w, area.x + area.w, eased);
            const bottom = between(start.y + start.h, area.y + area.h, eased);
            return { ...area, x, y, w: right - x, h: bottom - y };
          }),
        );
        emit();
      },
      finish,
    );
    cancelTween = cancel;
    stopAnimation = () => {
      cancelTween?.();
      finish();
    };
  }

  function commit(next: readonly Area[], saveOptions?: { immediate?: boolean }): void {
    areas = settle(updateAreaLinks(areas, named(next)));
    remember();
    emit();
    options.onChange?.(saveOptions);
  }

  function transition(next: readonly Area[], view: Window | null | undefined): void {
    const from = visibleAreas();
    stopAnimation?.();
    areas = settle(updateAreaLinks(areas, named(next)));
    busy = true;
    animatePlacement(from, view, [], () => {
      busy = false;
      remember();
      options.onChange?.();
    });
  }

  function adopt(
    rectangles: readonly GroupRectangle[],
    {
      size: nextSize,
      inferLinks = false,
      animateFolds = false,
      view,
    }: { size?: Size; inferLinks?: boolean; animateFolds?: boolean; view?: Window | null } = {},
  ): void {
    if (!animateFolds) stopAnimation?.();
    const from = visibleAreas();
    if (nextSize && nextSize.width > 0 && nextSize.height > 0) size = { ...nextSize };
    const previous = new Map(panelsOf(areas).map((area) => [area.group, area]));
    const foldChanged: string[] = [];
    const placed: Area[] = named(
      rectangles.map(({ id, x, y, w, h, collapsed, links, tabs, edge }) => {
        const effectiveEdge = edge ?? options.getStyle?.(id)?.edge;
        let fold: CollapseState | undefined = collapsed?.axis ? collapsed : undefined;
        if (!fold && (collapsed?.letter === "h" || collapsed?.letter === "v")) {
          const axis: Axis = collapsed.letter === "h" ? "x" : "y";
          const startPos = axis === "x" ? x : y;
          const endPos = axis === "x" ? x + w : y + h;
          const extent = axis === "x" ? size.width : size.height;
          const trailing = startPos === 0 || (endPos !== extent && (effectiveEdge === "left" || effectiveEdge === "top"));
          fold = { axis, size: collapsed.size, trailing, before: collapsed.before };
        }
        const old = previous.get(id);
        if (animateFolds && old && Boolean(old.collapsed) !== Boolean(fold)) foldChanged.push(id);
        return { id: old?.id ?? newId(), group: id, name: id, x, y, w, h, links, collapsed: fold, tabs, edge: effectiveEdge };
      }),
    );
    areas = settle(inferLinks ? inferAreaLinks(placed, size) : updateAreaLinks(placed, placed, false));
    remember();
    if (foldChanged.length) animatePlacement(from, view, foldChanged);
    else emit();
  }

  function geometry(): NormalizedGeometry[] {
    const { width, height } = size;
    if (!width || !height) return [];
    return panelsOf(areas).map((area) => {
      const { left, top, right, bottom } = areaSides(area);
      return {
        id: area.group!,
        left: left / width,
        top: top / height,
        right: right / width,
        bottom: bottom / height,
        links: area.links,
        collapsed: area.collapsed,
      };
    });
  }

  function fitToSize(next: Size): boolean {
    if (!next.width || !next.height) return false;
    if (!basis) {
      size = { ...next };
      return false;
    }
    if (busy || held) return false;
    if (next.width === size.width && next.height === size.height) return false;
    size = { ...next };
    areas = settle(updateAreaLinks(basis.areas, fitAreas(basis.areas, basis.size, next, minimum, rigid, source), false));
    return true;
  }

  function resized(width: number, height: number): boolean {
    const changed = fitToSize({ width, height });
    emit();
    if (changed) options.onChange?.();
    return changed;
  }

  function vacateAreas(groupId: string): Area[] | null {
    const area = areas.find((candidate) => candidate.group === groupId);
    if (!area) return null;
    const panels = panelsOf(areas);
    return removeArea(panels, area.id) ?? panels.filter((panel) => panel.id !== area.id);
  }

  function removeGroup(groupId: string): boolean {
    const next = vacateAreas(groupId);
    if (!next) return false;
    commit(next);
    return true;
  }

  function placeInEmpty(emptyId: string, groupId: string): boolean {
    const empty = areas.find((candidate) => candidate.id === emptyId && candidate.group === null);
    if (!empty) return false;
    const vacated = vacateAreas(groupId) ?? panelsOf(areas);
    commit([...vacated, { ...empty, group: groupId, name: groupId }]);
    return true;
  }

  function splitGroup(targetGroupId: string, side: Side, sourceGroupId: string, createNewGroup = false): boolean {
    const target = areas.find((candidate) => candidate.group === targetGroupId);
    if (!target) return false;
    if (!createNewGroup && sourceGroupId === targetGroupId) return shiftToHalf(targetGroupId, side);
    const amount = Math.floor((side === "left" || side === "right" ? target.w : target.h) / 2);
    const nextBase = splitArea(areas, target.id, side, amount, { id: newId(), group: null });
    const created = nextBase.find((candidate) => candidate.group === null && !areas.some((old) => old.id === candidate.id));
    if (!created) return false;
    const vacated = sourceGroupId !== targetGroupId
      ? (panelsOf(nextBase).find((a) => a.group === sourceGroupId)
        ? removeArea(panelsOf(nextBase), panelsOf(nextBase).find((a) => a.group === sourceGroupId)!.id) ??
          panelsOf(nextBase).filter((a) => a.group !== sourceGroupId)
        : panelsOf(nextBase))
      : panelsOf(nextBase);
    commit([...vacated, { ...created, group: sourceGroupId, name: sourceGroupId }]);
    return true;
  }

  function shiftToHalf(groupId: string, side: Side, view?: Window | null): boolean {
    const target = areas.find((candidate) => candidate.group === groupId);
    if (!target || busy) return false;
    const opposite: Record<Side, Side> = { left: "right", right: "left", top: "bottom", bottom: "top" };
    const axis: Axis = side === "left" || side === "right" ? "x" : "y";
    const span = axis === "x" ? target.w : target.h;
    const amount = Math.min(Math.floor(span / 2), span - minimum(target, axis));
    if (amount < GapMinimum) return false;
    transition(splitArea(areas, target.id, opposite[side], amount, { id: newId(), group: null }), view);
    return true;
  }

  function splitEmpty(groupId: string, side: Side, view?: Window | null): boolean {
    const area = areas.find((candidate) => candidate.group === groupId);
    if (!area || busy || area.collapsed) return false;
    const axis: Axis = side === "left" || side === "right" ? "x" : "y";
    const span = axis === "x" ? area.w : area.h;
    const amount = Math.min(Math.floor(span / 2), span - minimum(area, axis));
    if (amount < GapMinimum) return false;
    transition(splitArea(areas, area.id, side, amount, { id: newId(), group: null }), view);
    return true;
  }

  function freePlace(): Area | null {
    const fits = getSnapshot().empties.filter((area) => area.w >= minW && area.h >= minH);
    return [...fits].sort((a, b) => b.w * b.h - a.w * a.h)[0] ?? null;
  }

  async function toggleFold(groupId: string, style: { tabs?: string; edge?: TabEdge } | undefined, wasSelected: boolean): Promise<boolean> {
    const area = areas.find((candidate) => candidate.group === groupId);
    if (!area || busy || held || !options.requestFold) return false;
    if (!area.collapsed && !wasSelected) return false;
    const currentStyle = { tabs: style?.tabs ?? "standard", edge: style?.edge ?? "top" };
    if (!area.collapsed && currentStyle.tabs === "none") return false;
    busy = true;
    emit();
    try {
      if (area.collapsed?.axis !== undefined && area.collapsed.trailing !== undefined) {
        await options.requestFold("toggleFold", { group: groupId, side: sideOf(area.collapsed.axis, area.collapsed.trailing) });
        return true;
      }
      const sideways = currentStyle.edge === "left" || currentStyle.edge === "right";
      const preferredFor = (axis: Axis): boolean => {
        const start = axis === "x" ? area.x : area.y;
        const end = axis === "x" ? area.x + area.w : area.y + area.h;
        const extent = axis === "x" ? size.width : size.height;
        if (start === 0 && end < extent) return true;
        if (end === extent && start > 0) return false;
        return currentStyle.edge === "left" || currentStyle.edge === "top";
      };
      for (const axis of sideways ? (["x", "y"] as const) : (["y", "x"] as const)) {
        const preferred = preferredFor(axis);
        for (const trailing of [preferred, !preferred]) {
          if (await options.requestFold("toggleFold", { group: groupId, side: sideOf(axis, trailing) })) return true;
        }
      }
      return false;
    } finally {
      busy = false;
      emit();
    }
  }

  function snapOnRelease(base: readonly Area[], grab: Grab, moved: ReturnType<typeof drag>, reach: number, from: number | undefined) {
    if (!reach) return moved;
    const extent = grab.axis === "x" ? size.width : size.height;
    const min = grab.pos + drag(base, grab, -extent, minimum, { size, rigid, push: false }).applied;
    const max = grab.pos + drag(base, grab, extent, minimum, { size, rigid, push: false }).applied;
    const off = snap(moved.panels, grab, moved.applied, reach, { size, min, max, from });
    return off ? drag(base, grab, moved.applied + off, minimum, { size, rigid, push: false }) : moved;
  }

  function boundaryMotion(base: readonly Area[], grab: Grab, reach: number, refresh: () => void, from?: number) {
    const { axis } = grab;
    const extent = axis === "x" ? size.width : size.height;
    const byName = new Map(base.filter((a) => a.name).map((area) => [area.name!, area]));
    const byArea = new Map(base.filter((a) => a.name).map((area) => [area.id, area.name!]));
    let plans: FoldBoundaryResult | undefined;
    const active = (increasing: boolean) =>
      grab.edges
        .filter(({ trailing }) => !grab.part || trailing !== increasing)
        .map(({ id, trailing }) => `${byArea.get(id) ?? ""}.${sideOf(axis, trailing)}`);
    const first = grab.edges[0];
    const ready = first && options.requestFold
      ? (options.requestFold("foldBoundary", {
          group: byArea.get(first.id),
          side: sideOf(axis, first.trailing),
          start: grab.pos / Math.max(extent, 1),
          preview: true,
          edges: { increasing: active(true), decreasing: active(false) },
        }) as Promise<FoldBoundaryResult | undefined>).then((result) => {
          plans = result;
          refresh();
        })
      : Promise.resolve();

    function project(panels: readonly Area[], delta: number, release: boolean) {
      const moved = drag(panels, grab, delta, minimum, { size, rigid, push: false });
      const plan = plans?.[delta > 0 ? "increasing" : "decreasing"];
      const requested = (grab.pos + delta) / Math.max(extent, 1);
      if (plan && Math.sign(delta) * (requested - plan.threshold) > 1e-9) {
        const folds = plan.groups.map((entry) => ({ ...entry, areaId: byName.get(entry.group)?.id }));
        const toFold = new Map(folds.map((entry) => [entry.areaId, entry.collapsed]));
        if (folds.every(({ areaId }) => areaId && panels.some((area) => area.id === areaId && !area.collapsed))) {
          const target = Math.round(plan.position * extent) - grab.pos;
          const compactMinimum = (panel: Area, along: Axis) => {
            if (!toFold.has(panel.id)) return minimum(panel, along);
            const width = axis === "x" ? panel.w : panel.h;
            return width - Math.abs(target);
          };
          const compact = drag(panels, grab, target, compactMinimum, { size, rigid, push: false });
          if (compact.applied === target) {
            return {
              ...compact,
              folds: folds.map(({ group, collapsed, tabs, edge }) => ({ group, collapsed, tabs, edge })),
              panels: compact.panels.map((panel) => (toFold.has(panel.id) ? { ...panel, collapsed: toFold.get(panel.id) } : panel)),
            };
          }
        }
      }
      return {
        ...(release && delta ? snapOnRelease(panels, grab, moved, reach, from) : moved),
        folds: [] as FoldPlanEntry[],
      };
    }

    const contacts = (delta: number): string[] => (delta && from === undefined ? active(delta > 0) : []);
    return { ready, project, contacts };
  }

  function followDivider(view: Window, pointerId: number, move: (event: PointerEvent) => void, finish: (released: boolean) => void) {
    let frame = 0;
    let latestEvent: PointerEvent | null = null;
    const flush = () => {
      frame = 0;
      const ev = latestEvent;
      latestEvent = null;
      if (ev) move(ev);
    };
    const end = (released: boolean) => {
      if (frame) {
        view.cancelAnimationFrame(frame);
        frame = 0;
      }
      if (released && latestEvent) {
        const ev = latestEvent;
        latestEvent = null;
        move(ev);
      } else {
        latestEvent = null;
      }
      view.removeEventListener("pointermove", update, true);
      view.removeEventListener("pointerup", release, true);
      view.removeEventListener("pointercancel", cancel, true);
      view.removeEventListener("blur", onBlur);
      finish(released);
    };
    const update = (event: PointerEvent) => {
      if (event.pointerId !== pointerId) return;
      if (!event.buttons) {
        end(true);
        return;
      }
      latestEvent = event;
      if (!frame) frame = view.requestAnimationFrame(flush);
    };
    const release = (event: PointerEvent) => {
      if (event.pointerId === pointerId) end(true);
    };
    const cancel = (event: PointerEvent) => {
      if (event.pointerId === pointerId) end(false);
    };
    const onBlur = () => end(false);
    view.addEventListener("pointermove", update, true);
    view.addEventListener("pointerup", release, true);
    view.addEventListener("pointercancel", cancel, true);
    view.addEventListener("blur", onBlur);
    return end;
  }

  function runPointerDrag({
    initialHeld,
    event,
    stageEl,
    setup,
  }: {
    initialHeld: HeldSash;
    event: PointerEvent;
    stageEl: HTMLElement;
    setup: (base: readonly Area[], refresh: () => void) => {
      update: (ev: PointerEvent) => void;
      changed: () => boolean;
      ready: () => Promise<unknown>;
      project: (released: boolean) => { panels: Area[]; folds: FoldPlanEntry[]; pos?: number };
      contacts: () => string[];
    };
  }): void {
    if (busy || held || stopAnimation || event.button !== 0) return;
    event.preventDefault();
    const base = areas;
    const view = stageEl.ownerDocument.defaultView!;
    let finished = false;
    let previewFolded = new Set<string>();
    held = initialHeld;
    const ctrl = setup(base, () => {
      if (!finished && ctrl.changed()) preview();
    });
    const applyFoldDiff = (folds: readonly FoldPlanEntry[], nextAreas: Area[], afterSet?: () => void) => {
      const nextFolded = new Set(folds.map((entry) => entry.group));
      const toggled = [...new Set([...previewFolded, ...nextFolded])].filter(
        (id) => previewFolded.has(id) !== nextFolded.has(id),
      );
      previewFolded = nextFolded;
      if (toggled.length) {
        const from = visibleAreas();
        areas = nextAreas;
        afterSet?.();
        animatePlacement(from, view, toggled);
      } else {
        areas = nextAreas;
        afterSet?.();
        emit();
      }
    };
    const preview = () => {
      const moved = ctrl.project(false);
      options.onFoldPreview?.(moved.folds);
      if (moved.pos !== undefined) held = { ...initialHeld, pos: moved.pos };
      applyFoldDiff(moved.folds, settle(moved.panels));
    };
    const finish = async (released: boolean) => {
      finished = true;
      if (released && ctrl.changed()) await ctrl.ready();
      if (released && ctrl.changed()) {
        const moved = ctrl.project(true);
        options.onFoldPreview?.(moved.folds);
        held = null;
        applyFoldDiff(moved.folds, settle(updateAreaLinks(base, moved.panels, true, ctrl.contacts())), remember);
      } else {
        stopAnimation?.();
        options.onFoldPreview?.([]);
        areas = base;
        held = null;
        remember();
        emit();
      }
      options.onChange?.({ immediate: released && ctrl.changed() });
    };
    emit();
    followDivider(view, event.pointerId, (ev) => { ctrl.update(ev); preview(); }, (released) => { void finish(released); });
  }

  function startSash(sash: Grab, event: PointerEvent, stageEl: HTMLElement): void {
    const { axis } = sash;
    const coord = axis === "x" ? "clientX" : "clientY";
    const box = stageEl.getBoundingClientRect();
    const at = axis === "x" ? event.clientY - box.top : event.clientX - box.left;
    const mode = event.ctrlKey ? "tear" : event.shiftKey ? "through" : "line";
    const grab = grabAt(areas, size, axis, sash.pos, at, mode, rigid, source) ?? sash;
    const origin = event[coord];
    let delta = 0;
    runPointerDrag({
      initialHeld: { axis, pos: grab.pos, at },
      event,
      stageEl,
      setup: (base, refresh) => {
        const motion = boundaryMotion(base, grab, snapReach(), refresh, mode === "tear" ? grab.pos : undefined);
        return {
          update: (ev) => { delta = Math.round(ev[coord] - origin); },
          changed: () => delta !== 0,
          ready: () => motion.ready,
          project: (released) => {
            const moved = motion.project(base, delta, released);
            return { panels: moved.panels, folds: moved.folds, pos: grab.pos + moved.applied };
          },
          contacts: () => motion.contacts(delta),
        };
      },
    });
  }

  function startCorner(corner: Corner, event: PointerEvent, stageEl: HTMLElement): void {
    const originX = event.clientX;
    const originY = event.clientY;
    let deltaX = 0;
    let deltaY = 0;
    runPointerDrag({
      initialHeld: { axis: "corner", pos: 0, at: 0 },
      event,
      stageEl,
      setup: (base, refresh) => {
        const reach = snapReach();
        const horizontal = boundaryMotion(base, corner.x, reach, refresh);
        const vertical = boundaryMotion(base, corner.y, reach, refresh);
        return {
          update: (ev) => {
            deltaX = Math.round(ev.clientX - originX);
            deltaY = Math.round(ev.clientY - originY);
          },
          changed: () => deltaX !== 0 || deltaY !== 0,
          ready: () => Promise.all([horizontal.ready, vertical.ready]),
          project: (released) => {
            const first = horizontal.project(base, deltaX, released);
            const second = vertical.project(first.panels, deltaY, released);
            return { panels: second.panels, folds: [...first.folds, ...second.folds] };
          },
          contacts: () => [...horizontal.contacts(deltaX), ...vertical.contacts(deltaY)],
        };
      },
    });
  }

  function setTearing(value: boolean): void {
    if (tearing === value) return;
    tearing = value;
    emit();
  }

  function setHovered(id: string | null): void {
    if (hovered === id) return;
    hovered = id;
    emit();
  }

  function measureFoldMetrics(
    windowName: string,
    groupElements: ReadonlyMap<string, HTMLElement>,
    stripVar: string,
    readCssLength: (el: HTMLElement, variable: string) => number,
  ) {
    const strips: Record<string, [number, number]> = {};
    for (const area of panelsOf(areas)) {
      const groupId = area.group;
      if (!groupId) continue;
      const el = groupElements.get(groupId);
      const style = options.getStyle?.(groupId);
      if (!el?.parentElement || !style) continue;
      const current = Math.round(readCssLength(el, stripVar));
      let sideways = current;
      if (style.edge !== "left" && style.edge !== "right" && style.tabs !== "icons") {
        const probe = el.ownerDocument.createElement(el.localName);
        probe.className = el.className;
        probe.classList.remove(`tabs-${style.tabs}`, `tabs-edge-${style.edge ?? "top"}`, "collapsed");
        probe.classList.add("tabs-icons", "tabs-edge-left");
        probe.style.cssText =
          "position:absolute;visibility:hidden;pointer-events:none;border:0;padding:0;margin:0;width:0;height:0;";
        el.parentElement.append(probe);
        sideways = Math.round(readCssLength(probe, stripVar));
        probe.remove();
      }
      if (Number.isFinite(current) && Number.isFinite(sideways)) strips[groupId] = [sideways, current];
    }
    return {
      window: windowName,
      extent: [size.width, size.height],
      minimum: [minW, minH],
      strips,
    };
  }

  return {
    subscribe,
    getSnapshot,
    sashKey,
    isHeld,
    adopt,
    geometry,
    resized,
    removeGroup,
    placeInEmpty,
    splitGroup,
    shiftToHalf,
    splitEmpty,
    freePlace,
    toggleFold,
    startSash,
    startCorner,
    setTearing,
    setHovered,
    measureFoldMetrics,
  };
}
