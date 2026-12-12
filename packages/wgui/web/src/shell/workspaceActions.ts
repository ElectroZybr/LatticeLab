import type { ExportId, LatticeValue, NodeId } from "../../packages/lattice-sdk/src/index.ts";
import { client } from "../client.js";

interface WorkspaceActionCache {
  nodeId: NodeId | null;
  actions: Map<string, ExportId>;
  pending: Promise<Map<string, ExportId>> | null;
}

const cache: WorkspaceActionCache = {
  nodeId: null,
  actions: new Map(),
  pending: null,
};

function findWorkspaceNodeId(): NodeId {
  const nodes = client.sdk.getState().nodes;
  const workspace = nodes.find((node) => node.type === "Workspace" && !node.retiring);
  if (!workspace) throw new Error("Workspace node is not available");
  return workspace.id;
}

async function resolveActionId(name: string): Promise<ExportId> {
  const nodeId = findWorkspaceNodeId();
  if (cache.nodeId !== nodeId) {
    cache.nodeId = nodeId;
    cache.actions = new Map();
    cache.pending = null;
  }
  const existing = cache.actions.get(name);
  if (existing !== undefined) return existing;

  if (!cache.pending) {
    cache.pending = client.sdk
      .node(nodeId)
      .then((description) => {
        const next = new Map<string, ExportId>();
        for (const entry of description.exports) {
          if (entry.kind === "action") next.set(entry.name, entry.id);
        }
        if (cache.nodeId === nodeId) cache.actions = next;
        return next;
      })
      .finally(() => {
        if (cache.nodeId === nodeId) cache.pending = null;
      });
  }
  const actions = await cache.pending;
  const id = actions.get(name);
  if (id === undefined) throw new Error(`Workspace action '${name}' is not available`);
  return id;
}

/** Resets cached Workspace action IDs (for tests or reconnects). */
export function resetWorkspaceActionCache(): void {
  cache.nodeId = null;
  cache.actions = new Map();
  cache.pending = null;
}

export async function invokeWorkspaceAction<T = unknown>(name: string, args: LatticeValue[] = []): Promise<T> {
  const exportId = await resolveActionId(name);
  const result = await client.sdk.invoke(exportId, args);
  return (Array.isArray(result) ? result[0] : result) as T;
}

export function addPanelAction(name: string, kind: string, group: string, windowName: string): Promise<void> {
  return invokeWorkspaceAction<void>("add_panel", [name, kind, group, windowName]);
}

export function removePanelAction(name: string): Promise<void> {
  return invokeWorkspaceAction<void>("remove_panel", [name]);
}

export function arrangeWorkspaceAction(spec: Record<string, unknown>): Promise<void> {
  return invokeWorkspaceAction<void>("arrange", [spec as LatticeValue]);
}

export function foldBoundaryAction<T = unknown>(spec: Record<string, unknown>): Promise<T> {
  return invokeWorkspaceAction<T>("fold_boundary", [spec as LatticeValue]);
}

export function toggleFoldAction(
  group: string,
  side: string,
  layoutEdits: number,
  layoutRevision: number,
): Promise<boolean> {
  return invokeWorkspaceAction<boolean>("toggle_fold", [group, side, layoutEdits, layoutRevision]);
}

export function snapBoundaryAction(id: ExportId, source: ExportId, value: number, gesture?: string): Promise<boolean> {
  const args: LatticeValue[] = gesture ? [id, source, value, gesture] : [id, source, value];
  return invokeWorkspaceAction<boolean>("snap_boundary", args);
}

export function reportWindowStateAction(
  name: string,
  state: Record<string, unknown>,
  revision: number,
  groupMinimum?: [number, number],
): Promise<void> {
  const args: LatticeValue[] = groupMinimum
    ? [name, state as LatticeValue, revision, groupMinimum]
    : [name, state as LatticeValue, revision];
  return invokeWorkspaceAction<void>("window_state", args);
}

export function removeWindowAction(name: string): Promise<void> {
  return invokeWorkspaceAction<void>("remove_window", [name]);
}
