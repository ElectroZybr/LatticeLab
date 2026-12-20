// The user's values against the configuration, from the package Serialization by agreement (no build dependency):
// its node (type `Serializer`) exports `changes`, `overrides`, `revert`, `revertRange`, `revertRow`, `saveVariant` and
// `saveConfig`.
import { effectScope, onScopeDispose, shallowReactive, watch, type EffectScope } from "vue";
import {
  useAction, useNode, useParam,
  type ExportId, type LatticeValue, type NodeId, type ParamOverrides, type TableOverrides,
} from "wgui";

export interface SaveTarget {
  name: string;
  section?: string | null;
  resource?: boolean;
  defaultPath?: string;
  extensions?: string[];
  count: number;
}

interface OverridesPayload {
  params?: Record<string, LatticeValue>;
  ranges?: Record<string, [number, number]>;
  tables?: Record<string, Record<string, Record<string, LatticeValue>>>;
  sections?: Record<string, { path: string; count: number }>;
  modified?: Record<string, number>;
  targets?: Record<string, SaveTarget[]>;
  choices?: number[];
}

export interface ConfigOverridesState {
  params: Map<ExportId, LatticeValue>;
  ranges: Map<ExportId, [number, number]>;
  tables: Map<ExportId, Map<number, Record<string, LatticeValue>>>;
  sections: Map<NodeId, { path: string; count: number }>;
  modified: Map<NodeId, number>;
  targets: Map<NodeId, SaveTarget[]>;
  choices: Set<ExportId>;
  available: boolean;
  saved: number;
}

export interface ConfigStore {
  readonly overrides: ConfigOverridesState;
  readonly paramOverrides: ParamOverrides;
  readonly tableOverrides: TableOverrides;
  revert(id: ExportId): Promise<void>;
  revertRange(id: ExportId): Promise<void>;
  revertRow(table: ExportId, row: number): Promise<void>;
  saveVariant(path: string, name: string): Promise<void>;
  saveConfig(nodeId: NodeId, filePath: string, section?: string | null): Promise<void>;
}

function createConfigStore(): ConfigStore {
  const overrides = shallowReactive<ConfigOverridesState>({
    params: new Map(),
    ranges: new Map(),
    tables: new Map(),
    sections: new Map(),
    modified: new Map(),
    targets: new Map(),
    choices: new Set(),
    available: false,
    saved: 0,
  });

  const serializer = useNode({ type: "Serializer" });
  const changesParam = useParam<number>(serializer, "changes");
  const overridesAction = useAction(serializer, "overrides");
  const revertAction = useAction(serializer, "revert");
  const revertRangeAction = useAction(serializer, "revertRange");
  const revertRowAction = useAction(serializer, "revertRow");
  const saveVariantAction = useAction(serializer, "saveVariant");
  const saveConfigAction = useAction(serializer, "saveConfig");
  let latest = 0;

  function clearOverrides(): void {
    overrides.params = new Map();
    overrides.ranges = new Map();
    overrides.tables = new Map();
    overrides.sections = new Map();
    overrides.modified = new Map();
    overrides.targets = new Map();
    overrides.choices = new Set();
    overrides.available = false;
  }

  async function refresh(): Promise<void> {
    if (!overridesAction.ready) return;
    const request = ++latest;
    const [raw] = await overridesAction.invoke().catch(() => [null]);
    if (request !== latest || !raw || typeof raw !== "object") return;
    const result = raw as unknown as OverridesPayload;
    overrides.params = new Map(Object.entries(result.params ?? {}).map(([id, value]) => [Number(id), value]));
    overrides.ranges = new Map(Object.entries(result.ranges ?? {}).map(([id, range]) => [Number(id), range]));
    overrides.tables = new Map(Object.entries(result.tables ?? {}).map(([node, rows]) => [
      Number(node),
      new Map(Object.entries(rows ?? {}).map(([row, cols]) => [Number(row), cols])),
    ]));
    overrides.sections = new Map(Object.entries(result.sections ?? {}).map(([id, section]) => [Number(id), section]));
    overrides.modified = new Map(Object.entries(result.modified ?? {}).map(([id, count]) => [Number(id), count]));
    overrides.targets = new Map(Object.entries(result.targets ?? {}).map(([id, list]) => [Number(id), list]));
    overrides.choices = new Set((result.choices ?? []).map(Number));
  }

  watch(
    [() => serializer.id, () => overridesAction.ready, () => revertAction.ready, () => changesParam.id, () => changesParam.value],
    ([id, hasOverrides, hasRevert, hasChanges]) => {
      const ready = id !== null && hasOverrides && hasRevert && hasChanges !== undefined;
      if (!ready) { ++latest; clearOverrides(); return; }
      overrides.available = true;
      void refresh();
    },
    { immediate: true },
  );

  const revert = async (id: ExportId): Promise<void> => { await revertAction.invoke(id); await refresh(); };
  const revertRange = async (id: ExportId): Promise<void> => { await revertRangeAction.invoke(id); await refresh(); };
  const revertRow = async (table: ExportId, row: number): Promise<void> => { await revertRowAction.invoke(table, row); await refresh(); };
  const saveVariant = async (path: string, name: string): Promise<void> => {
    await saveVariantAction.invoke(path, name);
    ++overrides.saved;
    await refresh();
  };
  const saveConfig = async (nodeId: NodeId, filePath: string, section: string | null = null): Promise<void> => {
    await (section ? saveConfigAction.invoke(nodeId, filePath, section) : saveConfigAction.invoke(nodeId, filePath));
    ++overrides.saved;
    await refresh();
  };

  const paramOverrides: ParamOverrides = {
    get available() { return overrides.available; },
    get params() { return overrides.params; },
    get ranges() { return overrides.ranges; },
    revert,
    revertRange,
  };
  const tableOverrides: TableOverrides = {
    get available() { return overrides.available; },
    get tables() { return overrides.tables; },
    revertRow,
  };
  return { overrides, paramOverrides, tableOverrides, revert, revertRange, revertRow, saveVariant, saveConfig };
}

let activeScope: EffectScope | null = null;
let activeStore: ConfigStore | null = null;
let users = 0;

/** Ref-counted Serializer overrides store; starts on first panel mount and disposes when the last unmounts. */
export function useConfigOverrides(): ConfigStore {
  if (!activeStore) {
    activeScope = effectScope(true);
    activeStore = activeScope.run(createConfigStore)!;
  }
  ++users;
  onScopeDispose(() => {
    if (--users > 0) return;
    activeScope?.stop();
    activeScope = null;
    activeStore = null;
  }, true);
  return activeStore;
}

export function defaultSavePath(nodePath: string | undefined, isRoot: boolean, target: SaveTarget | null): string {
  if (target?.defaultPath) return target.defaultPath;
  if (isRoot) return "user/configs/config.yaml";
  const parts = String(nodePath ?? "").split("/").slice(1).flatMap((seg) => seg.split(":")).filter(Boolean).map((seg) => seg.toLowerCase());
  return parts.length ? `user/config/${parts.join("/")}/custom.toml` : "user/config/custom.toml";
}

export function saveFileFilters(isRoot: boolean, target: SaveTarget | null): Array<{ name: string; extensions: string[] }> {
  if (target?.resource && target.extensions?.length) {
    const exts = target.extensions.map((ext) => String(ext).replace(/^\./, ""));
    return [{ name: `${target.name} (${exts.map((e) => `*.${e}`).join(", ")})`, extensions: exts }];
  }
  const yaml = { name: "YAML", extensions: ["yaml", "yml"] };
  const toml = { name: "TOML", extensions: ["toml"] };
  const json = { name: "JSON", extensions: ["json"] };
  return isRoot ? [yaml, toml, json] : [toml, yaml, json];
}
