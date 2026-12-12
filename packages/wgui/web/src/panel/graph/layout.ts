import { withAlpha } from "../chart/format.ts";

export const GRID_STEP = 32;

export interface GraphPoint { x: number; y: number }
export interface GraphNodeInput { data: Record<string, unknown> & { id: string; parent?: string; role?: string } }
export interface GraphEdgeInput { data: Record<string, unknown> & { id: string; source: string; target: string } }
export interface GraphTooltip { title: string; sub?: string }

export interface GraphTheme {
  bg: string;
  bgSecondary: string;
  text: string;
  textMuted: string;
  border: string;
  accent: string;
  ok: string;
  warning: string;
  danger: string;
  mono: string;
  sans: string;
}

export interface TieredGridOptions<D extends Record<string, unknown> = Record<string, unknown>> {
  groupBy(data: D): string;
  clusterBy?(data: D): string;
  isHub(data: D): boolean;
  isVirtual?(data: D): boolean;
  sortKey(data: D): string;
  groupByCluster?: boolean;
  step?: number;
}

export const svgDataUri = (svg: string): string => `data:image/svg+xml,${encodeURIComponent(svg)}`;

const naturalCompare = (a: unknown, b: unknown): number =>
  String(a ?? "").localeCompare(String(b ?? ""), undefined, { numeric: true });

const snapCoord = (value: number, step = GRID_STEP): number => Math.round(value / step) * step || 0;

export function snapPositionsToGrid(
  entries: Array<{ id: string; x: number; y: number }>,
  step = GRID_STEP,
  occupiedEntries: Array<{ id: string; x: number; y: number }> = [],
): Map<string, GraphPoint> {
  const occupied = new Set(occupiedEntries.map((f) => `${snapCoord(f.x, step)},${snapCoord(f.y, step)}`));
  const placed = new Map<string, GraphPoint>();
  for (const entry of entries) {
    const baseGx = Math.round(entry.x / step) || 0;
    const baseGy = Math.round(entry.y / step) || 0;
    let bestGx = baseGx, bestGy = baseGy;
    let found = !occupied.has(`${bestGx * step || 0},${bestGy * step || 0}`);
    for (let radius = 1; !found && radius <= 64; ++radius) {
      const candidates: Array<{ gx: number; gy: number; dist2: number }> = [];
      for (let dx = -radius; dx <= radius; ++dx) {
        for (let dy = -radius; dy <= radius; ++dy) {
          if (Math.max(Math.abs(dx), Math.abs(dy)) === radius) {
            candidates.push({ gx: baseGx + dx, gy: baseGy + dy, dist2: dx * dx + dy * dy });
          }
        }
      }
      candidates.sort((l, r) => l.dist2 - r.dist2 || l.gy - r.gy || l.gx - r.gx);
      for (const cand of candidates) {
        if (!occupied.has(`${cand.gx * step || 0},${cand.gy * step || 0}`)) {
          bestGx = cand.gx; bestGy = cand.gy; found = true; break;
        }
      }
    }
    const x = bestGx * step || 0;
    const y = bestGy * step || 0;
    occupied.add(`${x},${y}`);
    placed.set(entry.id, { x, y });
  }
  return placed;
}

function layoutTieredBlock(
  leaves: GraphNodeInput[],
  adjacency: Map<string, Set<string>>,
  options: TieredGridOptions,
  step: number,
): Array<{ id: string; x: number; y: number }> {
  if (leaves.length === 1) return [{ id: leaves[0]!.data.id, x: 0, y: 0 }];
  const hubs = leaves.filter((n) => options.isHub(n.data)).sort((a, b) => naturalCompare(options.sortKey(a.data), options.sortKey(b.data)));
  const spokes = leaves.filter((n) => !options.isHub(n.data)).sort((a, b) => naturalCompare(options.sortKey(a.data), options.sortKey(b.data)));

  if (hubs.length === 1 && spokes.length === 1) {
    return [{ id: hubs[0]!.data.id, x: 0, y: 0 }, { id: spokes[0]!.data.id, x: step * 3, y: 0 }];
  }
  if (hubs.length > 0 && spokes.length > 0) {
    const buckets = new Map<string, GraphNodeInput[]>(hubs.map((h) => [h.data.id, []]));
    for (let i = 0; i < spokes.length; ++i) {
      const spoke = spokes[i]!;
      const neighbors = adjacency.get(spoke.data.id);
      const owner = hubs.find((h) => neighbors?.has(h.data.id)) ?? hubs[i % hubs.length]!;
      buckets.get(owner.data.id)!.push(spoke);
    }
    const items: Array<{ id: string; x: number; y: number }> = [];
    const pitch = step * 2, spokeY = step * 3, gap = step * 3;
    let xCursor = 0;
    for (const hub of hubs) {
      const bucket = buckets.get(hub.data.id) ?? [];
      if (!bucket.length) { items.push({ id: hub.data.id, x: xCursor, y: 0 }); xCursor += gap; continue; }
      const cols = Math.min(bucket.length, 4);
      for (let idx = 0; idx < bucket.length; ++idx) {
        items.push({ id: bucket[idx]!.data.id, x: xCursor + (idx % cols) * pitch, y: spokeY + Math.floor(idx / cols) * pitch });
      }
      const maxX = xCursor + (cols - 1) * pitch;
      items.push({ id: hub.data.id, x: snapCoord((xCursor + maxX) / 2, step), y: 0 });
      xCursor = maxX + gap;
    }
    return items;
  }
  const ordered = [...hubs, ...spokes];
  const cols = Math.min(4, Math.max(1, Math.ceil(Math.sqrt(ordered.length))));
  const pitch = step * 3;
  return ordered.map((node, idx) => ({ id: node.data.id, x: (idx % cols) * pitch, y: Math.floor(idx / cols) * pitch }));
}

export function computeTieredGridLayout(
  nodes: GraphNodeInput[],
  edges: GraphEdgeInput[],
  options: TieredGridOptions,
): Map<string, GraphPoint> {
  const step = options.step ?? GRID_STEP;
  const parentIds = new Set(nodes.map((n) => n.data.parent).filter(Boolean));
  const leaves = nodes.filter((n) => !parentIds.has(n.data.id) && n.data.role !== "cluster" && n.data.role !== "machine");
  if (!leaves.length) return new Map();

  const leafIds = new Set(leaves.map((n) => n.data.id));
  const adjacency = new Map<string, Set<string>>();
  for (const edge of edges) {
    const { source, target } = edge.data;
    if (!leafIds.has(source) || !leafIds.has(target)) continue;
    if (!adjacency.has(source)) adjacency.set(source, new Set());
    if (!adjacency.has(target)) adjacency.set(target, new Set());
    adjacency.get(source)!.add(target);
    adjacency.get(target)!.add(source);
  }

  const byGroup = new Map<string, GraphNodeInput[]>();
  for (const leaf of leaves) {
    const group = options.groupBy(leaf.data) || leaf.data.id;
    const list = byGroup.get(group);
    if (list) list.push(leaf); else byGroup.set(group, [leaf]);
  }

  const blocks = Array.from(byGroup.entries()).map(([name, groupLeaves]) => ({
    name,
    cluster: options.clusterBy ? (groupLeaves.map((n) => options.clusterBy!(n.data)).find(Boolean) ?? "") : "",
    isVirtual: options.isVirtual ? groupLeaves.every((n) => options.isVirtual!(n.data)) : false,
    leaves: groupLeaves,
  })).sort((a, b) => {
    if (a.isVirtual !== b.isVirtual) return a.isVirtual ? 1 : -1;
    if (options.groupByCluster) {
      const cmp = naturalCompare(a.cluster, b.cluster);
      if (cmp !== 0) return cmp;
    }
    return naturalCompare(a.name, b.name);
  }).map((group) => {
    const raw = layoutTieredBlock(group.leaves, adjacency, options, step);
    const minX = Math.min(...raw.map((i) => i.x));
    const minY = Math.min(...raw.map((i) => i.y));
    const maxX = Math.max(...raw.map((i) => i.x));
    const maxY = Math.max(...raw.map((i) => i.y));
    return {
      cluster: group.cluster,
      width: maxX - minX,
      height: maxY - minY,
      items: raw.map((item) => ({ id: item.id, x: item.x - minX, y: item.y - minY })),
    };
  });

  const rows: Array<{ cluster: string; blocks: typeof blocks }> = [];
  if (options.groupByCluster) {
    for (const block of blocks) {
      const last = rows.at(-1);
      if (last && last.cluster === block.cluster && last.blocks.length < 3) last.blocks.push(block);
      else rows.push({ cluster: block.cluster, blocks: [block] });
    }
  } else {
    for (let i = 0; i < blocks.length; i += 3) rows.push({ cluster: "", blocks: blocks.slice(i, i + 3) });
  }

  const allEntries: Array<{ id: string; x: number; y: number }> = [];
  const blockGap = step * 4, rowGap = options.groupByCluster ? step * 5 : step * 4;
  let yCursor = 0;
  for (const row of rows) {
    let xCursor = 0, rowHeight = 0;
    for (const block of row.blocks) {
      for (const item of block.items) allEntries.push({ id: item.id, x: xCursor + item.x, y: yCursor + item.y });
      xCursor += block.width + blockGap;
      rowHeight = Math.max(rowHeight, block.height);
    }
    yCursor += rowHeight + rowGap;
  }
  return snapPositionsToGrid(allEntries, step);
}

export function baseGraphStylesheet(theme: GraphTheme, extraRules: Record<string, unknown>[] = []): Record<string, unknown>[] {
  return [
    { selector: 'node[role="cluster"]', style: { shape: "round-rectangle", "background-color": withAlpha(theme.bgSecondary, 0.25), "border-width": 1, "border-color": withAlpha(theme.border, 0.55), "border-style": "solid", padding: 16, label: "" } },
    { selector: 'node[role="cluster"][?isVirtual], node[role="machine"][?isVirtual]', style: { "border-style": "dashed" } },
    { selector: 'node[role="machine"]', style: { shape: "round-rectangle", "background-color": withAlpha(theme.bgSecondary, 0.45), "border-width": 1, "border-color": withAlpha(theme.border, 0.7), padding: 16, label: "" } },
    { selector: 'node[role="machine"]:selected, node[role="cluster"]:selected', style: { "border-color": withAlpha(theme.accent, 0.8) } },
    { selector: 'node[role="device"], node[role="machine-collapsed"]', style: { shape: "rectangle", width: 28, height: 28, "background-opacity": 0, "background-fit": "contain", "background-width": "26px", "background-height": "26px", "background-image-opacity": 1, "border-width": 0, "overlay-opacity": 0, label: "" } },
    { selector: 'node[role="machine-collapsed"]', style: { width: 30, height: 30, "background-width": "28px", "background-height": "28px" } },
    ...extraRules,
    { selector: "edge", style: { width: 1, "curve-style": "straight", "source-distance-from-node": 4, "target-distance-from-node": 4, "line-color": withAlpha(theme.textMuted, 0.55), "source-arrow-color": withAlpha(theme.textMuted, 0.8), "target-arrow-color": withAlpha(theme.textMuted, 0.8), "source-arrow-shape": "none", "target-arrow-shape": "vee", "arrow-scale": 0.65, "line-style": "solid", "overlay-opacity": 0, label: "" } },
    { selector: 'edge[edgeKind="independent"]', style: { "source-arrow-shape": "vee", "target-arrow-shape": "vee", "line-style": "solid" } },
    { selector: 'edge[edgeKind="dependent"]', style: { "source-arrow-shape": "vee", "target-arrow-shape": "vee", "line-style": "dashed", "line-dash-pattern": [5, 3] } },
    { selector: 'edge[edgeKind="one-way"]', style: { "source-arrow-shape": "none", "target-arrow-shape": "vee", "line-style": "solid" } },
    { selector: "edge[?measured]", style: { "line-color": withAlpha(theme.text, 0.65), "source-arrow-color": withAlpha(theme.text, 0.85), "target-arrow-color": withAlpha(theme.text, 0.85) } },
    { selector: "edge[?contradicted], edge[^usable]", style: { "line-color": theme.danger, "source-arrow-color": theme.danger, "target-arrow-color": theme.danger } },
    { selector: "edge.shared", style: { width: 1.5, "line-color": theme.warning, "source-arrow-color": theme.warning, "target-arrow-color": theme.warning } },
    { selector: "edge:selected", style: { width: 1.6, "line-color": theme.accent, "source-arrow-color": theme.accent, "target-arrow-color": theme.accent } },
  ];
}
