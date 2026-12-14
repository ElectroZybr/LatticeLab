import {
  computed, effectScope, onScopeDispose, reactive, ref, shallowReactive, shallowRef, toValue, watch,
  type ComputedRef, type EffectScope, type MaybeRefOrGetter, type Ref, type ShallowRef,
} from "vue";
import type {
  ExportDescriptor, ExportId, LatticeValue, LinkInfo, NodeDescription, NodeId, ParamRules,
} from "../../packages/lattice-sdk/src/index.ts";
import { client } from "../client.js";
import { messageOf, mirror } from "./mirror.ts";
import { nodeIdOf, useNodes, type NodeFilter, type NodeSource } from "./nodes.ts";

interface WatchedOverlay { value?: LatticeValue; link?: LinkInfo | null; referenceCount?: number; }
interface Described {
  description: ShallowRef<NodeDescription | null>;
  error: Ref<string | null>;
  loading: Ref<boolean>;
  scope: EffectScope;
  refresh(): Promise<void>;
}
interface RefCache<K, V> { get(key: K): V | undefined; acquire(key: K): V; release(key: K): void; }

function createRefCache<K, V>(create: (key: K) => V, destroy: (value: V) => void): RefCache<K, V> {
  const entries = new Map<K, { value: V; users: number }>();
  return {
    get: (key) => entries.get(key)?.value,
    acquire: (key) => {
      let item = entries.get(key);
      if (!item) { item = { value: create(key), users: 0 }; entries.set(key, item); }
      ++item.users;
      return item.value;
    },
    release: (key) => {
      const item = entries.get(key);
      if (!item || --item.users > 0) return;
      destroy(item.value);
      entries.delete(key);
    },
  };
}

function syncCache<K, V>(active: Map<K, V>, ids: Set<K>, cache: RefCache<K, V>): void {
  for (const id of [...active.keys()]) {
    if (!ids.has(id)) { cache.release(id); active.delete(id); }
  }
  for (const id of ids) {
    if (!active.has(id)) active.set(id, cache.acquire(id));
  }
}

const watched = createRefCache<ExportId, { overlay: ShallowRef<WatchedOverlay | null>; off: () => void }>(
  (id) => {
    const overlay = shallowRef<WatchedOverlay | null>(null);
    const off = client.sdk.watch(id, (value, link, referenceCount) => {
      overlay.value = { value, link, ...(referenceCount !== undefined ? { referenceCount } : {}) };
    });
    return { overlay, off };
  },
  (entry) => entry.off(),
);

const described = createRefCache<NodeId, Described>(
  (id) => {
    const description = shallowRef<NodeDescription | null>(null);
    const error = ref<string | null>(null);
    const loading = ref(false);
    const scope = effectScope(true);
    let request = 0;

    async function refresh(): Promise<void> {
      const mine = ++request;
      if (!mirror.value.connected) { description.value = null; error.value = null; loading.value = false; return; }
      loading.value = description.value === null;
      try {
        const next = await client.sdk.node(id);
        if (mine !== request) return;
        for (const exp of next.exports) { const w = watched.get(exp.id); if (w) w.overlay.value = null; }
        description.value = next;
        error.value = null;
      } catch (failure) {
        if (mine !== request) return;
        description.value = null;
        error.value = messageOf(failure);
      } finally {
        if (mine === request) loading.value = false;
      }
    }

    scope.run(() => watch([() => mirror.value.connected, () => mirror.value.revision], () => { void refresh(); }, { immediate: true }));
    return { description, error, loading, scope, refresh };
  },
  (entry) => entry.scope.stop(),
);

function useDescribed(node: NodeSource): ShallowRef<Described | null> {
  const current = shallowRef<Described | null>(null);
  watch(() => nodeIdOf(node), (id, _, onCleanup) => {
    if (id === null) return;
    current.value = described.acquire(id);
    onCleanup(() => { current.value = null; described.release(id); });
  }, { immediate: true });
  return current;
}

/** The exports of a node; null while it is absent, offline or not yet described. */
export function useDescription(node: NodeSource): ComputedRef<NodeDescription | null> {
  const current = useDescribed(node);
  return computed(() => current.value?.description.value ?? null);
}

const findExport = (node: NodeDescription | null, kind: ExportDescriptor["kind"], name: string | undefined) =>
  (name ? node?.exports.find((entry) => entry.kind === kind && entry.name === name) : undefined);

/** Live descriptor of a single named parameter, backed by the shared `useDescription` and watch caches. */
export function useWatchedParam(node: NodeSource, name: MaybeRefOrGetter<string | undefined>): ComputedRef<ExportDescriptor | undefined> {
  const description = useDescription(node);
  const entry = computed(() => findExport(description.value, "param", toValue(name)));
  const live = shallowRef<{ overlay: ShallowRef<WatchedOverlay | null> } | null>(null);
  watch(() => entry.value?.id, (id, _, onCleanup) => {
    if (id === undefined) return;
    live.value = watched.acquire(id);
    onCleanup(() => { live.value = null; watched.release(id); });
  }, { immediate: true });
  return computed(() => {
    const base = entry.value;
    if (!base) return undefined;
    const overlay = live.value?.overlay.value;
    return overlay ? { ...base, ...overlay } : base;
  });
}

export interface Param<T extends LatticeValue> {
  readonly id: ExportId | undefined;
  readonly value: T | undefined;
  readonly rules: ParamRules | undefined;
  readonly error: string | null;
  /** Writes through the runtime; a refusal goes to `error`, the value stays the runtime's. */
  set(next: T): Promise<boolean>;
}

/** A parameter of a node, watched while the component lives. */
export function useParam<T extends LatticeValue = LatticeValue>(node: NodeSource, name: string): Param<T> {
  const entry = useWatchedParam(node, name);
  const error = ref<string | null>(null);
  watch(() => entry.value?.id, () => { error.value = null; });
  async function set(next: T): Promise<boolean> {
    const id = entry.value?.id;
    if (id === undefined) { error.value = `No parameter '${name}'`; return false; }
    try {
      await client.sdk.set(id, next);
      if (entry.value?.id === id) error.value = null;
      return true;
    } catch (failure) {
      if (entry.value?.id === id) error.value = messageOf(failure);
      return false;
    }
  }
  return reactive({
    id: computed(() => entry.value?.id), value: computed(() => entry.value?.value as T | undefined),
    rules: computed(() => entry.value?.rules), error, set,
  }) as Param<T>;
}

export interface Action { readonly ready: boolean; invoke(...args: LatticeValue[]): Promise<LatticeValue[]>; }

/** An action of a node; `invoke` before it is ready is refused, not queued. */
export function useAction(node: NodeSource, name: string): Action {
  const description = useDescription(node);
  const entry = computed(() => findExport(description.value, "action", name));
  const invoke = (...args: LatticeValue[]): Promise<LatticeValue[]> => {
    const id = entry.value?.id;
    return id === undefined ? Promise.reject(new Error(`No action '${name}'`)) : client.sdk.invoke(id, args);
  };
  return reactive({ ready: computed(() => entry.value !== undefined), invoke });
}

export interface NodeExports {
  readonly node: NodeDescription | null;
  readonly entries: ExportDescriptor[];
  readonly error: string | null;
  readonly loading: boolean;
  refresh(): Promise<void>;
  set(id: ExportId, value: LatticeValue): Promise<void>;
}

/** Live description and watched parameter values of a node, sharing the `useDescription` cache. */
export function useNodeExports(node: NodeSource, reloadKey?: MaybeRefOrGetter<unknown>): NodeExports {
  const current = useDescribed(node);
  const active = shallowReactive(new Map<ExportId, { overlay: ShallowRef<WatchedOverlay | null> }>());

  watch(() => current.value?.description.value?.exports, (list) => {
    syncCache(active, new Set(list?.filter((e) => e.kind === "param").map((e) => e.id)), watched);
  }, { immediate: true });
  if (reloadKey) watch(() => toValue(reloadKey), () => { void current.value?.refresh(); });
  onScopeDispose(() => { syncCache(active, new Set(), watched); }, true);

  const entries = computed<ExportDescriptor[]>(() =>
    current.value?.description.value?.exports.map((entry) => {
      const overlay = active.get(entry.id)?.overlay.value;
      return overlay ? { ...entry, ...overlay } : entry;
    }) ?? []);

  return reactive({
    node: computed(() => current.value?.description.value ?? null),
    entries,
    error: computed(() => current.value?.error.value ?? null),
    loading: computed(() => current.value?.loading.value ?? false),
    refresh: () => current.value?.refresh() ?? Promise.resolve(),
    set: async (id: ExportId, value: LatticeValue) => { await client.sdk.set(id, value); },
  }) as unknown as NodeExports;
}

export interface ChildExportHandle {
  nodeId: NodeId;
  exportId: ExportId;
  set(value: LatticeValue): Promise<void>;
}

/** Reactive map `child.name -> handle` for a named export on every matching child of `parent`. */
export function useChildExports(
  parent: NodeSource,
  filter: MaybeRefOrGetter<NodeFilter>,
  kind: ExportDescriptor["kind"],
  name: string,
): ComputedRef<ReadonlyMap<string, ChildExportHandle>> {
  const children = useNodes(filter, parent);
  const acquired = shallowReactive(new Map<NodeId, Described>());

  watch(() => children.value.map((c) => c.id), (list) => { syncCache(acquired, new Set(list), described); }, { immediate: true });
  onScopeDispose(() => { syncCache(acquired, new Set(), described); }, true);

  return computed(() => {
    const map = new Map<string, ChildExportHandle>();
    for (const child of children.value) {
      const match = findExport(acquired.get(child.id)?.description.value ?? null, kind, name);
      if (match) {
        map.set(child.name, {
          nodeId: child.id,
          exportId: match.id,
          set: async (value: LatticeValue) => { await client.sdk.set(match.id, value); },
        });
      }
    }
    return map;
  });
}
