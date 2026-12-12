import { withEmpties } from "./areas.ts";
import type { CollapseState, Side, TabEdge } from "./areas.ts";

export type SplitAxis = "columns" | "rows";

export interface LayoutPanelInput {
  name: string;
  group?: string;
}

export interface LayoutGroupSpec {
  group: string;
  weight?: number;
  tabs?: string;
  edge?: TabEdge;
  collapsed?: CollapseState;
  left?: number;
  top?: number;
  right?: number;
  bottom?: number;
  links?: Partial<Record<Side, string>>;
}

export interface LayoutNodeSpec {
  axis?: SplitAxis;
  children?: LayoutNodeSpec[];
  group?: string;
  weight?: number;
  background?: boolean;
  tabs?: string;
  edge?: TabEdge;
}

export interface LayoutWindowSpec {
  name: string;
  monitor?: string;
  root?: LayoutNodeSpec;
  rects?: LayoutGroupSpec[];
}

export interface LayoutSpec {
  windows: LayoutWindowSpec[];
}

export interface PlacedGroup {
  id: string;
  weight?: number;
  views?: string[];
  tabs?: string;
  edge?: TabEdge;
  collapsed?: CollapseState;
  background?: boolean;
  left?: number;
  top?: number;
  right?: number;
  bottom?: number;
  links?: Partial<Record<Side, string>>;
  children?: undefined;
  axis?: undefined;
}

// A division of the window between its areas: no id, no views of its own.
export interface PlacedSplit {
  id?: undefined;
  background?: undefined;
  weight?: number;
  axis?: SplitAxis;
  children: PlacedNode[];
}

export type PlacedNode = PlacedGroup | PlacedSplit;

export interface LayoutWindowResult {
  name: string;
  monitor?: string;
  root?: PlacedNode | null;
  rects?: PlacedGroup[];
}

export interface GroupBox extends PlacedGroup {
  group: string | null;
  x: number;
  y: number;
  w: number;
  h: number;
}

export const defaultEdge = (tabs?: string): TabEdge => (tabs === "icons" ? "left" : "top");

const axes: Record<SplitAxis, { place: "x" | "y"; size: "w" | "h" }> = {
  columns: { place: "x", size: "w" },
  rows: { place: "y", size: "h" },
};

// The members of a group are open panel IDs. An unused group contributes no weight to its split.
export function layoutWindows(
  { windows }: LayoutSpec,
  panels: readonly LayoutPanelInput[],
  placements = new Map<string, Map<string, string[]>>(),
  styles = new Map<string, { tabs?: string; edge?: TabEdge; collapsed?: CollapseState }>(),
): LayoutWindowResult[] {
  const members = new Map<string, string[]>();
  for (const { name, group } of panels) {
    const key = group ?? "unassigned";
    const list = members.get(key) ?? [];
    list.push(name);
    members.set(key, list);
  }

  const result: LayoutWindowResult[] = windows.map(({ name, monitor, root, rects }) => {
    const declared = new Map<string, string[]>();
    placements.set(name, declared);
    let nextBackground = 0;

    function groupArea({ group, weight, tabs, edge, collapsed, ...geometry }: LayoutGroupSpec): PlacedGroup | null {
      const views = members.get(group) ?? [];
      members.delete(group);
      declared.set(group, views);
      styles.set(group, { tabs, edge: edge || undefined, collapsed });
      return views.length ? { id: group, ...geometry, weight, views, ...styles.get(group) } : null;
    }

    function area(node?: LayoutNodeSpec): PlacedNode | null {
      if (!node) return null;
      const { axis, children, group, weight, background, tabs, edge } = node;
      if (children) {
        const visible = children.map(area).filter((entry): entry is PlacedNode => Boolean(entry));
        return visible.length ? { axis, weight, children: visible } : null;
      }
      if (background) {
        const id = `background-${name}-${++nextBackground}`;
        return { id, weight, views: [id], background };
      }
      return group ? groupArea({ group, weight, tabs, edge }) : null;
    }

    if (rects) return { name, monitor, rects: rects.map(groupArea).filter((entry): entry is PlacedGroup => Boolean(entry)) };
    return { name, monitor, root: area(root) };
  });
  const main = result.find(({ name }) => name === "main");
  if (!main) return result;

  // Panels whose group is absent stay accessible in the main window.
  const extras: PlacedGroup[] = [];
  for (const [group, views] of members) {
    placements.get(main.name)?.set(group, views);
    extras.push({ id: group, weight: 1, views });
  }
  if (main.rects) {
    main.rects.push(...extras);
  } else if (extras.length) {
    const children = main.root ? [{ ...main.root, weight: 3 }, ...extras] : extras;
    main.root = children.length === 1 ? children[0]! : { axis: "columns", children };
  }
  const occupied = (node: PlacedNode | null | undefined): boolean =>
    Boolean(node && (node.children ? node.children.some(occupied) : !node.background));
  return result.filter(({ name, root, rects }) => name === "main" || (rects ? rects.length > 0 : occupied(root)));
}

function partition(node: PlacedNode, box: { x: number; y: number; w: number; h: number }) {
  const { place, size } = axes[node.axis ?? "columns"];
  const children = node.children ?? [];
  const total = children.reduce((sum, child) => sum + (child.weight ?? 1), 0) || 1;
  let cumulative = 0;
  let start = 0;
  return children.map((child, index) => {
    cumulative += child.weight ?? 1;
    const end = index + 1 === children.length ? box[size] : Math.round(box[size] * (cumulative / total));
    const section = { ...box, [place]: box[place] + start, [size]: end - start };
    start = end;
    return { child, section };
  });
}

export function layoutRects(root: PlacedNode | null | undefined, width: number, height: number): Array<PlacedGroup & { x: number; y: number; w: number; h: number }> {
  const place = (node: PlacedNode, box: { x: number; y: number; w: number; h: number }): Array<PlacedGroup & { x: number; y: number; w: number; h: number }> =>
    node.children ? partition(node, box).flatMap(({ child, section }) => place(child, section)) : [{ ...node, ...box }];
  return root ? place(root, { x: 0, y: 0, w: width, h: height }) : [];
}

export function presetBoxes(window: LayoutWindowResult | undefined, width: number, height: number) {
  if (window?.rects) return fillGroupBoxes(window.rects, [], width, height);
  return layoutRects(window?.root, width, height).filter(({ background }) => !background);
}

export function sideBox(
  { left, top, right, bottom }: { left?: number; top?: number; right?: number; bottom?: number },
  width: number,
  height: number,
): { x: number; y: number; w: number; h: number } | null {
  if (
    left === undefined || top === undefined || right === undefined || bottom === undefined ||
    ![left, top, right, bottom].every(Number.isFinite) || left < 0 || top < 0 || right > 1 || bottom > 1
  ) {
    return null;
  }
  const x = Math.round(left * width);
  const y = Math.round(top * height);
  const w = Math.round(right * width) - x;
  const h = Math.round(bottom * height) - y;
  return w > 0 && h > 0 ? { x, y, w, h } : null;
}

export const boxesOverlap = (a: { x: number; y: number; w: number; h: number }, b: { x: number; y: number; w: number; h: number }): boolean =>
  a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;

export function fillGroupBoxes(
  groups: readonly PlacedGroup[],
  suggestions: ReadonlyArray<{ id: string; x: number; y: number; w: number; h: number }>,
  width: number,
  height: number,
): GroupBox[] {
  const regions: GroupBox[] = [];
  const overlaps = (box: { x: number; y: number; w: number; h: number }) => regions.some((region) => boxesOverlap(box, region));
  const missing: PlacedGroup[] = [];
  for (const group of groups) {
    const box = sideBox(group, width, height);
    if (box && !overlaps(box)) regions.push({ ...group, ...box, group: group.id });
    else missing.push(group);
  }
  for (const group of missing) {
    const suggestion = suggestions.find(({ id }) => id === group.id);
    let box: { x: number; y: number; w: number; h: number } | null = suggestion && !overlaps(suggestion) ? suggestion : null;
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
