// Pure topology graph transformation, tree resolution, and icon style rules for TopologyPanel.vue.
import type { GraphEdgeInput, GraphNodeInput, GraphTheme, NodeId, TreeNode } from "wgui";

export type GroupMode = "machines" | "clusters" | "none";
export interface DomainRow {
  id: string; node: string; device: string; kind: string; cluster: string;
  executors: string; status: string; tree_path: string; virtual: boolean;
}
export interface LinkRow {
  from: string; to: string; transport: string; duplex: string; observed?: string;
  spec_gbps: number; spec_us: number; bench_gbps: number; bench_us: number;
  usable?: boolean; resources?: string;
}
export interface EdgeSideMetrics {
  from: string; to: string; transport: string;
  specBw: number; specLat: number; benchBw: number; benchLat: number;
  effectiveBw: number; effectiveLat: number;
  measured: boolean; contradicted: boolean; usable: boolean; resources: string[];
}
export interface TopologyEdgeData {
  id: string; source: string; target: string;
  edgeKind: "independent" | "dependent" | "one-way";
  duplex: string; observed: string; arrow: string; transport: string;
  measured: boolean; contradicted: boolean; usable: boolean;
  resources: string[]; label: string; there: EdgeSideMetrics; back: EdgeSideMetrics | null;
}

export function formatBandwidth(gbps: number): string {
  if (!Number.isFinite(gbps) || gbps <= 0) return "—";
  if (gbps >= 1) return `${gbps >= 100 ? gbps.toFixed(0) : gbps.toFixed(1)} GB/s`;
  const mbps = gbps * 1000;
  return `${mbps >= 10 ? mbps.toFixed(0) : mbps.toFixed(1)} MB/s`;
}
export function formatLatency(us: number): string {
  if (!Number.isFinite(us) || us <= 0) return "—";
  if (us >= 1000) { const ms = us / 1000; return `${ms >= 10 ? ms.toFixed(1) : ms.toFixed(2)} ms`; }
  return `${us >= 10 ? us.toFixed(0) : us.toFixed(1)} µs`;
}
const splitResources = (text: unknown): string[] =>
  (typeof text === "string" && text.trim() ? text.split(",").map((p) => p.trim()).filter(Boolean) : []);
const nodeOf = (id: string): string => { const dot = id.indexOf("."); return dot === -1 ? "" : id.slice(0, dot); };
const machinePath = (treePath: unknown, name: string): string => {
  if (typeof treePath !== "string" || !treePath) return "";
  const m = `/Node:${name}`, idx = treePath.indexOf(m);
  return idx !== -1 ? treePath.slice(0, idx + m.length) : "";
};
const pickNodeStatus = (domains: DomainRow[]): string => {
  const s = domains.map((d) => d.status).filter(Boolean);
  return ["lost", "failed", "connecting", "offline", "host", "up", "ready"].find((p) => s.includes(p)) ?? s[0] ?? "";
};

function sideMetrics(row: LinkRow): EdgeSideMetrics {
  const specBw = Number(row.spec_gbps) || 0, specLat = Number(row.spec_us) || 0;
  const benchBw = Number(row.bench_gbps) || 0, benchLat = Number(row.bench_us) || 0;
  return {
    from: row.from, to: row.to, transport: row.transport || "", specBw, specLat, benchBw, benchLat,
    effectiveBw: benchBw > 0 ? benchBw : specBw, effectiveLat: benchLat > 0 ? benchLat : specLat,
    measured: benchBw > 0 || benchLat > 0, contradicted: Boolean(row.observed && row.observed !== row.duplex),
    usable: row.usable !== false, resources: splitResources(row.resources),
  };
}

function edgeSummaryLabel(there: EdgeSideMetrics, back: EdgeSideMetrics | null): string {
  const bwA = formatBandwidth(there.effectiveBw), latA = formatLatency(there.effectiveLat);
  if (!back) return `${bwA} · ${latA}`;
  const maxBw = Math.max(there.effectiveBw, back.effectiveBw);
  const bw = maxBw > 0 && Math.abs(there.effectiveBw - back.effectiveBw) > 0.2 * maxBw ? `${bwA} / ${formatBandwidth(back.effectiveBw)}` : bwA;
  const lat = there.effectiveLat > 0 && back.effectiveLat > 0 ? (there.effectiveLat + back.effectiveLat) / 2 : Math.max(there.effectiveLat, back.effectiveLat);
  return `${bw} · ${formatLatency(lat)}`;
}

export function buildGraphElements({ domains = [], links = [], groupMode = "machines", collapsedNodes = [] }: {
  domains?: DomainRow[]; links?: LinkRow[]; groupMode?: GroupMode; collapsedNodes?: string[];
}): { nodes: GraphNodeInput[]; edges: GraphEdgeInput[] } {
  const collapsedSet = new Set(collapsedNodes), byNode = new Map<string, DomainRow[]>(), domainById = new Map<string, DomainRow>();
  for (const d of domains) {
    domainById.set(d.id, d);
    const list = byNode.get(d.node);
    if (list) list.push(d); else byNode.set(d.node, [d]);
  }
  const nodes: GraphNodeInput[] = [];
  if (groupMode === "clusters") {
    const seen = new Set<string>();
    for (const d of domains) {
      if (!d.cluster || seen.has(d.cluster)) continue;
      seen.add(d.cluster);
      const grp = domains.filter((x) => x.cluster === d.cluster);
      nodes.push({ data: { id: `group:cluster:${d.cluster}`, label: d.cluster, role: "cluster", cluster: d.cluster, isVirtual: grp.length > 0 && grp.every((x) => Boolean(x.virtual)) } });
    }
  }
  for (const [nodeName, nodeDomains] of byNode.entries()) {
    const cluster = nodeDomains.find((d) => d.cluster)?.cluster ?? "";
    const parent = groupMode === "clusters" && cluster ? `group:cluster:${cluster}` : undefined;
    const isVirtual = nodeDomains.length > 0 && nodeDomains.every((d) => Boolean(d.virtual));
    if (groupMode !== "none") {
      const collapsed = collapsedSet.has(nodeName);
      nodes.push({
        data: {
          id: `group:node:${nodeName}`, ...(parent ? { parent } : {}),
          label: collapsed ? `${nodeName} (${nodeDomains.length})` : nodeName,
          role: collapsed ? "machine-collapsed" : "machine", node: nodeName, cluster,
          deviceCount: nodeDomains.length, status: pickNodeStatus(nodeDomains),
          treePath: nodeDomains.map((d) => machinePath(d.tree_path, nodeName)).find(Boolean) ?? "", isVirtual,
        },
      });
      if (collapsed) continue;
    }
    for (const d of nodeDomains) {
      nodes.push({
        data: {
          id: d.id, ...(groupMode !== "none" ? { parent: `group:node:${nodeName}` } : {}),
          label: d.device || d.id, fullId: d.id, role: "device", node: d.node, device: d.device,
          kind: d.kind || "gpu", cluster: d.cluster || "", executors: d.executors || "",
          status: d.status || "", treePath: d.tree_path || "", isVirtual: Boolean(d.virtual),
        },
      });
    }
  }
  const validIds = new Set(nodes.map((n) => n.data.id));
  const endpoint = (id: string): string | null => {
    const d = domainById.get(id);
    return !d ? null : (groupMode !== "none" && collapsedSet.has(d.node) ? `group:node:${d.node}` : d.id);
  };
  const used = new Set<number>(), seenEdges = new Set<string>(), edges: GraphEdgeInput[] = [];
  for (let i = 0; i < links.length; ++i) {
    if (used.has(i)) continue;
    used.add(i);
    const row = links[i]!, source = endpoint(row.from), target = endpoint(row.to);
    if (!source || !target || source === target || !validIds.has(source) || !validIds.has(target)) continue;
    let partner = -1;
    if (row.duplex !== "one-way") {
      for (let j = i + 1; j < links.length; ++j) {
        if (used.has(j)) continue;
        const cand = links[j]!;
        if (cand.from === row.to && cand.to === row.from && cand.duplex === row.duplex && (cand.transport === row.transport || nodeOf(row.from) !== nodeOf(row.to))) {
          partner = j; break;
        }
      }
      if (partner !== -1) used.add(partner);
    }
    const there = sideMetrics(row), backRow = partner !== -1 ? links[partner]! : null, back = backRow ? sideMetrics(backRow) : null;
    const duplex = row.duplex || "one-way", baseId = `edge:${duplex}:${source}->${target}:${there.transport}`;
    let id = baseId;
    for (let s = 2; seenEdges.has(id); ++s) id = `${baseId}#${s}`;
    seenEdges.add(id);
    edges.push({
      data: {
        id, source, target, edgeKind: duplex === "dependent" ? "dependent" : (duplex === "one-way" ? "one-way" : "independent"),
        duplex, observed: row.observed || backRow?.observed || "", arrow: duplex === "dependent" ? "↔" : (duplex === "one-way" ? "→" : "⇄"),
        transport: back && back.transport !== there.transport ? `${there.transport} / ${back.transport}` : there.transport,
        measured: there.measured || Boolean(back?.measured), contradicted: there.contradicted || Boolean(back?.contradicted),
        usable: there.usable && (back ? back.usable : true),
        resources: Array.from(new Set([...there.resources, ...(back ? back.resources : [])])),
        label: edgeSummaryLabel(there, back), there, back,
      },
    });
  }
  return { nodes, edges };
}

export function findTreeNodeId(treeNodes: readonly TreeNode[], targetPath: string, fallbackNode = "", fallbackDevice = ""): NodeId | null {
  if (!treeNodes.length) return null;
  const byId = new Map(treeNodes.map((n) => [n.id, n]));
  const pathOf = (id: NodeId): string => {
    const parts: string[] = [];
    for (let n = byId.get(id); n && n.depth > 0; n = n.parent != null ? byId.get(n.parent) : undefined) {
      parts.push(n.type ? (n.name ? `${n.type}:${n.name}` : n.type) : n.name);
    }
    return parts.length ? `/${parts.reverse().join("/")}` : "/";
  };
  if (targetPath) { const hit = treeNodes.find((n) => pathOf(n.id) === targetPath); if (hit) return hit.id; }
  if (!fallbackNode) return null;
  const root = treeNodes.find((n) => n.type === "Nodes" && !n.retiring);
  const machine = root && treeNodes.find((n) => n.parent === root.id && n.type === "Node" && n.name === fallbackNode && !n.retiring);
  if (!machine) return null;
  return (fallbackDevice && treeNodes.find((n) => n.parent === machine.id && n.name === fallbackDevice && !n.retiring)?.id) || machine.id;
}

const iconSvg = (kind: "cpu" | "gpu" | "machine", color: string): string => `data:image/svg+xml,${encodeURIComponent(
  kind === "cpu"
    ? `<svg xmlns="http://www.w3.org/2000/svg" width="28" height="28" viewBox="0 0 24 24" fill="none" stroke="${color}" stroke-width="1.6" stroke-linecap="round" stroke-linejoin="round"><rect x="5" y="5" width="14" height="14" rx="2"/><rect x="9" y="9" width="6" height="6" rx="0.8"/><path d="M9 2v3M15 2v3M9 19v3M15 19v3M2 9h3M2 15h3M19 9h3M19 15h3"/></svg>`
    : kind === "machine"
      ? `<svg xmlns="http://www.w3.org/2000/svg" width="30" height="30" viewBox="0 0 24 24" fill="none" stroke="${color}" stroke-width="1.6" stroke-linecap="round" stroke-linejoin="round"><rect x="3" y="4" width="18" height="7" rx="1.5"/><rect x="3" y="13" width="18" height="7" rx="1.5"/><circle cx="7" cy="7.5" r="0.8" fill="${color}"/><circle cx="7" cy="16.5" r="0.8" fill="${color}"/></svg>`
      : `<svg xmlns="http://www.w3.org/2000/svg" width="28" height="28" viewBox="0 0 24 24" fill="none" stroke="${color}" stroke-width="1.6" stroke-linecap="round" stroke-linejoin="round"><path d="M3 5v14"/><rect x="3" y="7" width="18" height="10" rx="1.6"/><circle cx="9.2" cy="12" r="2.4"/><circle cx="16.2" cy="12" r="2.4"/><path d="M7 17v2.2h6V17"/></svg>`,
)}`;

export function topologyIconRules(theme: GraphTheme): Record<string, unknown>[] {
  const palette: Array<[string, string]> = [
    ["host", theme.accent], ["connecting", theme.warning], ["lost", theme.danger],
    ["failed", theme.danger], ["offline", theme.textMuted], ["left", theme.textMuted], ["remote", theme.textMuted],
  ];
  const rule = (sel: string, kind: "cpu" | "gpu" | "machine", col: string) => ({ selector: sel, style: { "background-image": iconSvg(kind, col) } });
  const kinds = [["device\"][kind=\"cpu", "cpu"], ["device\"][kind=\"gpu", "gpu"], ["machine-collapsed", "machine"]] as const;
  return [
    ...kinds.map(([s, k]) => rule(`node[role="${s}"]`, k, theme.text)),
    ...palette.flatMap(([st, col]) => kinds.map(([s, k]) => rule(`node[role="${s}"][status="${st}"]`, k, col))),
    ...kinds.map(([s, k]) => rule(`node[role="${s}"]:selected`, k, theme.accent)),
  ];
}
