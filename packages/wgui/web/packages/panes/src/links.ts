import { linesOf, panelsOf, sharesBoundary } from "./areas.ts";
import type { Area, Axis, Side, Size } from "./areas.ts";

export function sideOf(axis: Axis, trailing: boolean): Side {
  return axis === "x" ? (trailing ? "right" : "left") : trailing ? "bottom" : "top";
}

export function areaSides(area: Pick<Area, "x" | "y" | "w" | "h">): Record<Side, number> {
  return { left: area.x, top: area.y, right: area.x + area.w, bottom: area.y + area.h };
}

export function sideSource(area: Area | undefined, axis: Axis, trailing: boolean): string {
  const side = sideOf(axis, trailing);
  return area?.links?.[side] ?? `${area?.name ?? area?.id ?? ""}.${side}`;
}

// A split preset establishes complete dividers along contiguous edges.
export function inferAreaLinks(areas: readonly Area[], size: Size): Area[] {
  const linked: Area[] = panelsOf(areas).map((area) => ({ ...area, links: {} }));
  const byId = new Map(linked.map((area) => [area.id, area]));
  for (const { axis, edges } of linesOf(linked, size, { includeBorders: true })) {
    const [first, ...followers] = edges;
    if (!first) continue;
    const source = sideSource(byId.get(first.id), axis, first.trailing);
    for (const { id, trailing } of followers) {
      const target = byId.get(id);
      if (target?.links) target.links[sideOf(axis, trailing)] = source;
    }
  }
  return linked;
}

interface IndexedEdge {
  area: Area;
  side: Side;
  axis: Axis;
  trailing: boolean;
  position: number;
  start: number;
  end: number;
}

function edges(areas: readonly Area[]): Map<string, IndexedEdge> {
  const result = new Map<string, IndexedEdge>();
  for (const area of panelsOf(areas)) {
    if (!area.name) continue;
    const sides = areaSides(area);
    for (const axis of ["x", "y"] as const) {
      for (const trailing of [false, true]) {
        const side = sideOf(axis, trailing);
        const [start, end] = axis === "x" ? [sides.top, sides.bottom] : [sides.left, sides.right];
        result.set(`${area.name}.${side}`, { area, side, axis, trailing, position: sides[side], start, end });
      }
    }
  }
  return result;
}

function touching(a: IndexedEdge | undefined, b: IndexedEdge | undefined): boolean {
  return Boolean(a && b && a.axis === b.axis && a.position === b.position && sharesBoundary(a, b));
}

// A local edit keeps links for sides that still move together. A new contact joins the two sides.
// A released divider can also join edges that were touching when it was grabbed.
export function updateAreaLinks(
  before: readonly Area[],
  after: readonly Area[],
  join = true,
  released: readonly string[] = [],
): Area[] {
  const old = edges(before);
  const next = edges(after);
  const result = new Map<string, Area>(panelsOf(after).map((area) => [area.id, { ...area, links: {} }]));
  const parents = new Map<string, string>();
  const source = (key: string): string => {
    const parent = parents.get(key);
    return parent ? source(parent) : key;
  };
  function link(a: string, b: string) {
    const from = source(a);
    const to = source(b);
    if (from !== to) parents.set(from, to);
  }

  const classes = new Map<string, string>();
  for (const [key, edge] of next) {
    let root = key;
    for (let target: string | undefined; ; ) {
      const owner = old.get(root);
      target = owner ? owner.area.links?.[owner.side] : undefined;
      if (!target) break;
      root = target;
    }
    const label = `${root}\0${edge.position}`;
    const existing = classes.get(label);
    if (existing) link(key, existing);
    else classes.set(label, key);
    if (next.get(root)?.position === edge.position || (!old.has(root) && !next.has(root) && old.get(key)?.position === edge.position)) {
      link(key, root);
    }
  }
  if (join) {
    const entries = [...next];
    const active = new Set(released);
    for (let i = 0; i < entries.length; ++i) {
      for (let j = i + 1; j < entries.length; ++j) {
        const [a, first] = entries[i]!;
        const [b, second] = entries[j]!;
        if (!touching(first, second)) continue;
        const beforeA = old.get(a);
        const beforeB = old.get(b);
        const deliberate = active.has(a) || active.has(b);
        // Bringing two outer sides into line is a join on that axis. An edit across the seam may
        // incidentally put already aligned sides end to end, but leaves their links alone.
        const endToEnd = Math.min(first.end, second.end) === Math.max(first.start, second.start);
        if (endToEnd && !deliberate && (!beforeA || !beforeB || beforeA.position === beforeB.position)) continue;
        if (deliberate || !touching(beforeA, beforeB)) link(b, a);
      }
    }
  }
  for (const [key, { area, side }] of next) {
    const root = source(key);
    const entry = result.get(area.id);
    if (root !== key && entry?.links) entry.links[side] = root;
  }
  return after.map((area) => result.get(area.id) ?? area);
}
