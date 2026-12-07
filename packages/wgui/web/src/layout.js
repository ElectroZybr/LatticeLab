import { withEmpties } from "./areas.js";
import { holeIdOf } from "./dockGrid.js";

const axes = { columns: { place: "x", size: "w", orientation: "HORIZONTAL" }, rows: { place: "y", size: "h", orientation: "VERTICAL" } };

// The members of a group are open panel IDs. An unused group contributes no weight to its split.
export function layoutWindows({ windows }, panels, placements = new Map(), styles = new Map()) {
  const members = new Map();
  for (const { name, group } of panels) {
    const key = group ?? "unassigned";
    if (!members.has(key)) members.set(key, []);
    members.get(key).push(name);
  }

  const result = windows.map(({ name, monitor, root, rects }) => {
    const declared = new Map();
    placements.set(name, declared);
    let nextBackground = 0;

    function groupArea({ group, weight, tabs, edge, collapsed, ...geometry }) {
      const views = members.get(group) ?? [];
      members.delete(group);
      declared.set(group, views);
      styles.set(group, { tabs, edge: edge || undefined, collapsed });
      return views.length ? { id: `layout-group-${group}`, ...geometry, weight, views, ...styles.get(group) } : null;
    }

    function area({ axis, children, group, weight, background, tabs, edge }) {
      if (children) {
        const visible = children.map(area).filter(Boolean);
        return visible.length ? { axis, weight, children: visible } : null;
      }
      if (background) {
        const id = `${holeIdOf(name)}-${++nextBackground}`;
        return { id, weight, views: [id], background };
      }
      return groupArea({ group, weight, tabs, edge });
    }

    if (rects) return { name, monitor, rects: rects.map(groupArea).filter(Boolean) };
    return { name, monitor, root: area(root) };
  });
  const main = result.find(({ name }) => name === "main");

  // Panels whose group is absent stay accessible in the main window.
  const extras = [];
  for (const [group, views] of members) {
    placements.get(main.name).set(group, views);
    extras.push({ id: `layout-group-${group}`, weight: 1, views });
  }
  if (main.rects) {
    main.rects.push(...extras);
  } else if (extras.length) {
    const children = main.root ? [{ ...main.root, weight: 3 }, ...extras] : extras;
    main.root = children.length === 1 ? children[0] : { axis: "columns", children };
  }
  const occupied = (node) => Boolean(node && (node.children ? node.children.some(occupied) : !node.background));
  return result.filter(({ name, root, rects }) => name === "main" || (rects ? rects.length : occupied(root)));
}

function partition(node, box) {
  const { place, size } = axes[node.axis];
  const total = node.children.reduce((sum, child) => sum + child.weight, 0);
  let cumulative = 0;
  let start = 0;
  return node.children.map((child, index) => {
    cumulative += child.weight;
    const end = index + 1 === node.children.length ? box[size] : Math.round(box[size] * (cumulative / total));
    const section = { ...box, [place]: box[place] + start, [size]: end - start };
    start = end;
    return { child, section };
  });
}

export function layoutRects(root, width, height) {
  const place = (node, box) => node.children
    ? partition(node, box).flatMap(({ child, section }) => place(child, section))
    : [{ ...node, ...box }];
  return root ? place(root, { x: 0, y: 0, w: width, h: height }) : [];
}

export function presetBoxes(window, width, height) {
  if (window?.rects) return fillGroupBoxes(window.rects, [], width, height);
  return layoutRects(window?.root, width, height).filter(({ background }) => !background);
}

export function layoutGrid(root, width, height, groupState) {
  const leaf = (node, size) => ({ type: "leaf", size, data: groupState(node) });
  const children = (node, box) => {
    const { size } = axes[node.axis];
    return partition(node, box).flatMap(({ child, section }) => {
      if (!child.children) return [leaf(child, section[size])];
      const inside = children(child, section);
      // Dockview's nested branches alternate axes. Put parallel divisions at the same level.
      return child.axis === node.axis ? inside : [{ type: "branch", size: section[size], data: inside }];
    });
  };
  const axis = root.axis ?? "columns";
  return {
    width, height, orientation: axes[axis].orientation,
    root: { type: "branch", size: axis === "columns" ? height : width, data: root.children ? children(root, { x: 0, y: 0, w: width, h: height }) : [leaf(root, width)] },
  };
}

export function sideBox({ left, top, right, bottom }, width, height) {
  if (![left, top, right, bottom].every(Number.isFinite) || left < 0 || top < 0 || right > 1 || bottom > 1) return null;
  const x = Math.round(left * width);
  const y = Math.round(top * height);
  const w = Math.round(right * width) - x;
  const h = Math.round(bottom * height) - y;
  return w > 0 && h > 0 ? { x, y, w, h } : null;
}

export const boxesOverlap = (a, b) => a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;

export function fillGroupBoxes(groups, suggestions, width, height) {
  const regions = [];
  const overlaps = (box) => regions.some((region) => boxesOverlap(box, region));
  const missing = [];
  for (const group of groups) {
    const box = sideBox(group, width, height);
    if (box && !overlaps(box)) regions.push({ ...group, ...box, group: group.id });
    else missing.push(group);
  }
  for (const group of missing) {
    const suggestion = suggestions.find(({ id }) => id === group.id);
    let box = suggestion && !overlaps(suggestion) ? suggestion : null;
    if (!box) {
      const empty = withEmpties(regions, { width, height }, () => "").filter((region) => region.group === null);
      const biggest = [...(empty.length ? empty : regions)].sort((a, b) => b.w * b.h - a.w * a.h)[0];
      if (!biggest) continue;
      const { x, y, w, h } = biggest;
      if (biggest.group === null) box = { x, y, w, h };
      else if (w >= h && w > 1) {
        biggest.w = Math.floor(w / 2);
        box = { x: x + biggest.w, y, w: w - biggest.w, h };
      } else if (h > 1) {
        biggest.h = Math.floor(h / 2);
        box = { x, y: y + biggest.h, w, h: h - biggest.h };
      }
    }
    if (box) regions.push({ ...group, x: box.x, y: box.y, w: box.w, h: box.h, group: group.id });
  }
  return regions;
}
