import { computed, isRef, reactive, toValue, type ComputedRef, type MaybeRefOrGetter } from "vue";
import type { ExportId, LatticeValue, NodeId, PendingChoice, TreeNode } from "../../packages/lattice-sdk/src/index.ts";
import { client } from "../client.js";
import { mirror } from "./mirror.ts";

export interface NodeFilter {
  type?: string;
  name?: string;
}

/** A node found by a query: `id` is null until exactly one candidate exists; several candidates are an `error`. */
export interface NodeRef {
  readonly id: NodeId | null;
  readonly error: string | null;
}

/** Where a composable takes its node: a found node, an id, or a getter of one. */
export type NodeSource = NodeRef | MaybeRefOrGetter<NodeId | null | undefined>;

export function nodeIdOf(source: NodeSource): NodeId | null {
  if (typeof source === "object" && source !== null && !isRef(source)) return source.id;
  return toValue(source) ?? null;
}

function matches(node: TreeNode, filter: NodeFilter): boolean {
  return !node.retiring && (filter.type === undefined || node.type === filter.type) &&
    (filter.name === undefined || node.name === filter.name);
}

function describe(filter: NodeFilter): string {
  return [filter.type, filter.name].filter(Boolean).join(":") || "node";
}

function single(candidates: () => TreeNode[], filter: MaybeRefOrGetter<NodeFilter>): NodeRef {
  const found = computed(candidates);
  return reactive({
    id: computed(() => (found.value.length === 1 ? found.value[0]!.id : null)),
    error: computed(() => {
      if (found.value.length < 2) return null;
      const paths = found.value.map((node) => client.sdk.pathOf(node.id)).join(", ");
      return `Ambiguous ${describe(toValue(filter))}: ${paths}`;
    }),
  });
}

/** The only node of the tree that matches the filter. */
export function useNode(filter: MaybeRefOrGetter<NodeFilter>): NodeRef {
  return single(() => mirror.value.nodes.filter((node) => matches(node, toValue(filter))), filter);
}

/** The only child of `parent` that matches the filter. */
export function useChild(parent: NodeSource, filter: MaybeRefOrGetter<NodeFilter>): NodeRef {
  return single(() => {
    const id = nodeIdOf(parent);
    return id === null ? [] : mirror.value.nodes.filter((node) => node.parent === id && matches(node, toValue(filter)));
  }, filter);
}

/** All active nodes matching `filter` (optionally limited to direct children of `parent`). */
export function useNodes(filter: MaybeRefOrGetter<NodeFilter>, parent?: NodeSource): ComputedRef<TreeNode[]> {
  return computed(() => {
    const query = toValue(filter);
    const parentId = parent === undefined ? undefined : nodeIdOf(parent);
    if (parent !== undefined && parentId === null) return [];
    return mirror.value.nodes.filter((node) =>
      (parentId === undefined || node.parent === parentId) && matches(node, query));
  });
}

export interface TreeMirror {
  readonly connected: boolean;
  readonly revision: number;
  readonly nodes: readonly TreeNode[];
  readonly pending: readonly PendingChoice[];
  pathOf(id: NodeId | null | undefined): string;
  choose(param: ExportId, value: LatticeValue): Promise<void>;
}

/** Read-only mirror of the runtime tree and pending choices. */
export function useTree(): TreeMirror {
  return reactive({
    connected: computed(() => mirror.value.connected),
    revision: computed(() => mirror.value.revision),
    nodes: computed(() => mirror.value.nodes),
    pending: computed(() => mirror.value.pending),
    pathOf: (id: NodeId | null | undefined) => client.sdk.pathOf(id),
    choose: async (param: ExportId, value: LatticeValue) => { await client.sdk.set(param, value); },
  });
}
