import { linesOf, panelsOf } from "./areas.js";

export function sideOf(axis, trailing) {
  return axis === "x" ? (trailing ? "right" : "left") : (trailing ? "bottom" : "top");
}

export function areaSides(area) {
  return { left: area.x, top: area.y, right: area.x + area.w, bottom: area.y + area.h };
}

export function sideSource(area, axis, trailing) {
  const side = sideOf(axis, trailing);
  return area.links?.[side] ?? `${area.name}.${side}`;
}

// A split preset establishes complete dividers, including collinear sides that end at a T junction.
export function inferAreaLinks(areas, size) {
  const linked = panelsOf(areas).map((area) => ({ ...area, links: {} }));
  const byId = new Map(linked.map((area) => [area.id, area]));
  for (const { axis, edges: [first, ...followers] } of linesOf(linked, size, { includeBorders: true })) {
    const source = sideSource(byId.get(first.id), axis, first.trailing);
    for (const { id, trailing } of followers) byId.get(id).links[sideOf(axis, trailing)] = source;
  }
  return linked;
}

function edges(areas) {
  const result = new Map();
  for (const area of panelsOf(areas)) {
    if (!area.name) continue;
    const sides = areaSides(area);
    for (const axis of ["x", "y"]) for (const trailing of [false, true]) {
      const side = sideOf(axis, trailing);
      const [start, end] = axis === "x" ? [sides.top, sides.bottom] : [sides.left, sides.right];
      result.set(`${area.name}.${side}`, { area, side, axis, trailing, position: sides[side], start, end });
    }
  }
  return result;
}

const touching = (a, b) => a && b && a.axis === b.axis && a.trailing !== b.trailing &&
  a.position === b.position && Math.min(a.end, b.end) > Math.max(a.start, b.start);

// A local edit keeps links for sides that still move together. A new contact joins the two sides.
// A deliberate push can also join edges that were touching when the divider was grabbed.
export function updateAreaLinks(before, after, join = true, pressed = []) {
  const old = edges(before);
  const next = edges(after);
  const result = new Map(panelsOf(after).map((area) => [area.id, { ...area, links: {} }]));
  const parents = new Map();
  const source = (key) => {
    const parent = parents.get(key);
    return parent ? source(parent) : key;
  };
  function link(a, b) {
    const from = source(a), to = source(b);
    if (from !== to) parents.set(from, to);
  }

  const classes = new Map();
  for (const [key, edge] of next) {
    let root = key;
    for (let target; (target = old.get(root)?.area.links?.[old.get(root).side]);) root = target;
    const label = `${root}\0${edge.position}`;
    if (classes.has(label)) link(key, classes.get(label));
    else classes.set(label, key);
    if (next.get(root)?.position === edge.position || (!old.has(root) && !next.has(root) && old.get(key)?.position === edge.position))
      link(key, root);
  }
  if (join) {
    const entries = [...next];
    const push = new Set(pressed);
    for (let i = 0; i < entries.length; ++i) for (let j = i + 1; j < entries.length; ++j) {
      const [a, first] = entries[i], [b, second] = entries[j];
      if (touching(first, second) && (push.has(a) || push.has(b) || !touching(old.get(a), old.get(b)))) link(b, a);
    }
  }
  for (const [key, { area, side }] of next) {
    const root = source(key);
    if (root !== key) result.get(area.id).links[side] = root;
  }
  return after.map((area) => result.get(area.id) ?? area);
}
