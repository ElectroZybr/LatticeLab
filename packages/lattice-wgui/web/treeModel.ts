import type { NodeId, TreeNode } from "wgui";

export interface NodeStatusInfo {
  state: string;
  detail: string;
}

export interface TreeRow {
  node: TreeNode;
  type: string;
  name: string;
  implementation: string;
  label: string;
  status: NodeStatusInfo | null;
  guides: boolean[];
  open: boolean;
  last: boolean;
  expandable: boolean;
  position: number;
  count: number;
}

export function nodeStatusOf(status: TreeNode["status"]): NodeStatusInfo | null {
  if (!status) return null;
  if (typeof status === "string") return { state: status, detail: "" };
  return { state: status.state, detail: status.detail ?? "" };
}

export function buildTreeRows(
  nodes: readonly TreeNode[],
  expanded: ReadonlyMap<NodeId, boolean>,
  needle: string,
): TreeRow[] {
  const entries = nodes.map((node) => {
    const type = node.type || node.name || "root";
    const name = node.type && node.name ? `:${node.name}` : "";
    const implementation = node.implementation && node.implementation !== node.type ? `::${node.implementation}` : "";
    const label = type + name + implementation;
    const searchText = `${label} ${node.name} ${node.type} ${node.implementation ?? ""} #${node.id}`.toLowerCase();
    return { node, type, name, implementation, label, status: nodeStatusOf(node.status), searchText };
  });

  let filtered = entries;
  if (needle) {
    const byId = new Map(entries.map((entry) => [entry.node.id, entry.node]));
    const included = new Set<NodeId>();
    for (const entry of entries) {
      if (!entry.searchText.includes(needle)) continue;
      for (let cur: TreeNode | undefined = entry.node; cur && !included.has(cur.id); cur = cur.parent !== null ? byId.get(cur.parent) : undefined) {
        included.add(cur.id);
      }
    }
    filtered = entries.filter(({ node }) => included.has(node.id));
  }

  const children = new Map<NodeId | null, typeof entries>();
  for (const entry of filtered) {
    const parent = entry.node.depth ? entry.node.parent : null;
    const bucket = children.get(parent);
    if (bucket) bucket.push(entry);
    else children.set(parent, [entry]);
  }

  const rows: TreeRow[] = [];
  function append(siblings: typeof entries, guides: boolean[]): void {
    siblings.forEach((entry, index) => {
      const { id, depth } = entry.node;
      const descendants = children.get(id);
      const open = Boolean(descendants && (needle || (expanded.get(id) ?? (depth === 0))));
      const last = index + 1 === siblings.length;
      rows.push({
        node: entry.node, type: entry.type, name: entry.name, implementation: entry.implementation,
        label: entry.label, status: entry.status, guides, open, last,
        expandable: Boolean(descendants), position: index + 1, count: siblings.length,
      });
      if (open && descendants) append(descendants, depth ? [...guides, !last] : guides);
    });
  }
  append(children.get(null) ?? [], []);
  return rows;
}
