// Shared ref-counted state and staged batch actions for PackagesPanel and PackagePanel.
import { computed, effectScope, onScopeDispose, shallowReactive, watch, type EffectScope } from "vue";
import { useAction, useLocale, useNode, useNodeExports, useTree, type ChildExportHandle, type NodeId } from "wgui";
import { useConfigOverrides } from "./config.ts";
import { computePackagePlan, applyStagedToggle } from "./packagePlan.ts";

export interface PackageDependency { id: string; requirement?: string; }
export interface PackageInstance { node: NodeId; path: string; host?: boolean; }
export interface PackageImplementation { api: string; name: string; }
export interface PackageInfo {
  id: string; name?: string; version?: string; description?: string; author?: string;
  license?: string; homepage?: string; path?: string; kernelApi?: string; lifecycle?: string;
  status: string; reason?: string; enabled: boolean; hasLibrary?: boolean; pendingRestart?: boolean;
  dependencies?: PackageDependency[]; requiredBy?: string[];
  instances?: PackageInstance[]; implementations?: PackageImplementation[];
}

const errorText = (failure: unknown): string =>
  (typeof failure === "object" && failure !== null && "message" in failure ? String(failure.message) : String(failure));

export function statusKind(status: string): "active" | "disabled" | "busy" | "error" {
  if (status === "loaded") return "active";
  if (status === "disabled" || status === "non_checked" || status === "valid" || status === "queued") return "disabled";
  return status === "unloading" ? "busy" : "error";
}
export function dotClass(status: string): string {
  const kind = statusKind(status);
  return kind === "active" ? "" : kind === "busy" ? "connecting" : kind === "disabled" ? "offline" : "failed";
}

function createPackagesStore() {
  const { overrides, revert } = useConfigOverrides();
  const { t } = useLocale("lattice-wgui", "packages");
  const tree = useTree();
  const host = useNode({ type: "FileSet", name: "Packages" });
  const listAction = useAction(host, "list");
  const enableAction = useAction(host, "enable");
  const unloadAction = useAction(host, "unload");
  const rescanAction = useAction(host, "rescan");
  const showPanel = useAction(useNode({ type: "Workspace" }), "show_panel");
  const hostExports = useNodeExports(host);

  const state = shallowReactive({
    items: [] as PackageInfo[], loading: false, scanning: false, applying: false,
    panelError: null as string | null, selectedId: null as string | null, packagesNodeId: null as NodeId | null,
    enabledParams: new Map<string, ChildExportHandle>() as ReadonlyMap<string, ChildExportHandle>,
    staged: new Map<string, boolean>(), busy: new Set<string>(), itemErrors: new Map<string, string>(),
    focusRequest: null as { id: string; seq: number } | null, previewRevertId: null as string | null,
  });

  watch(() => [host.id, hostExports.entries] as const, ([hostId, entries]) => {
    state.enabledParams = hostId === null ? new Map() : new Map(
      entries.filter((e) => e.kind === "param" && e.name !== "paths")
        .map((e) => [e.name, { nodeId: hostId, exportId: e.id, set: (v) => hostExports.set(e.id, v) }]),
    );
  }, { immediate: true });
  let latest = 0, focusSeq = 0;

  const stagedPlan = computed(() => computePackagePlan(state.items, state.staged));
  const statusLabel = (status: string): string =>
    (["loaded", "disabled", "unloading", "missing_dependency", "incompatible_version", "dependency_cycle", "failed"].includes(status)
      ? t(`status.${status}`) : status);
  const packageById = (id: string | null): PackageInfo | null => (id ? state.items.find((pkg) => pkg.id === id) ?? null : null);
  const isOverridden = (id: string): boolean => {
    const entry = state.enabledParams.get(id);
    return Boolean(entry && overrides.params.has(entry.exportId));
  };
  const configuredEnabled = (id: string): boolean | null => {
    const entry = state.enabledParams.get(id);
    return entry && overrides.params.has(entry.exportId) ? Boolean(overrides.params.get(entry.exportId)) : null;
  };
  const selectPackage = (id: string | null, { reveal = true } = {}): void => {
    state.selectedId = id;
    if (reveal && id) void showPanel.invoke("package", "details", "").catch(() => {});
  };
  const focusPackage = (id: string): void => {
    state.selectedId = id;
    state.focusRequest = { id, seq: ++focusSeq };
    void showPanel.invoke("package", "details", "").catch(() => {});
  };
  const setError = (id: string, msg: string | null): void => {
    const next = new Map(state.itemErrors); msg ? next.set(id, msg) : next.delete(id); state.itemErrors = next;
  };

  function pruneStaged(): void {
    const byId = new Map(state.items.map((p) => [p.id, p]));
    const next = new Map(state.staged);
    for (const [id, want] of next) if (!byId.has(id) || byId.get(id)!.enabled === want) next.delete(id);
    if (next.size !== state.staged.size) state.staged = next;
  }

  async function refreshPackages(): Promise<void> {
    const request = ++latest;
    if (!tree.connected || host.id === null) {
      state.items = []; state.packagesNodeId = null; state.loading = false;
      return;
    }
    state.packagesNodeId = host.id;
    if (!listAction.ready) return;
    state.loading = state.items.length === 0;
    try {
      const [list] = await listAction.invoke();
      if (request !== latest) return;
      state.items = Array.isArray(list) ? (list as unknown as PackageInfo[]) : [];
      state.panelError = null;
      if (state.selectedId && !state.items.some((pkg) => pkg.id === state.selectedId)) state.selectedId = null;
      pruneStaged();
    } catch (failure) { if (request === latest) state.panelError = errorText(failure); }
    finally { if (request === latest) state.loading = false; }
  }

  function stageToggle(pkg: PackageInfo, target: boolean): void {
    setError(pkg.id, null);
    state.staged = applyStagedToggle(state.items, state.staged, pkg, target);
  }
  const discardStaged = (): void => { state.staged = new Map(); state.itemErrors = new Map(); };

  async function applyStaged(): Promise<void> {
    const { toDisable, toEnable } = stagedPlan.value;
    if ((!toDisable.length && !toEnable.length) || state.applying) return;
    state.applying = true; state.panelError = null; state.itemErrors = new Map();
    try {
      for (const id of toDisable) {
        const entry = state.enabledParams.get(id);
        if (entry) await entry.set(false);
        else if (unloadAction.ready) await unloadAction.invoke(id, false);
      }
      for (const id of toEnable) {
        const entry = state.enabledParams.get(id);
        if (entry) await entry.set(true);
        else if (enableAction.ready) await enableAction.invoke(id, false);
      }
      state.staged = new Map();
    } catch (failure) { state.panelError = errorText(failure); }
    finally { state.applying = false; await refreshPackages(); }
  }

  async function revertEnabled(pkg: PackageInfo): Promise<void> {
    const entry = state.enabledParams.get(pkg.id);
    if (!entry) return;
    if (state.previewRevertId === pkg.id) state.previewRevertId = null;
    const busy = new Set(state.busy); busy.add(pkg.id); state.busy = busy; setError(pkg.id, null);
    try { await revert(entry.exportId); state.previewRevertId = null; await refreshPackages(); }
    catch (failure) { setError(pkg.id, errorText(failure)); }
    finally { const next = new Set(state.busy); next.delete(pkg.id); state.busy = next; }
  }

  async function rescanPackages(): Promise<void> {
    if (!rescanAction.ready || state.scanning) return;
    state.scanning = true; state.panelError = null;
    try { await rescanAction.invoke(); await refreshPackages(); }
    catch (failure) { state.panelError = errorText(failure); }
    finally { state.scanning = false; }
  }

  watch(() => [tree.connected, tree.revision, host.id, listAction.ready], () => { void refreshPackages(); }, { immediate: true });
  return {
    state, stagedPlan, statusLabel, packageById, isOverridden, configuredEnabled,
    selectPackage, focusPackage, refreshPackages, stageToggle, discardStaged, applyStaged, revertEnabled, rescanPackages,
  };
}

export type PackagesStore = ReturnType<typeof createPackagesStore>;
let activeScope: EffectScope | null = null, activeStore: PackagesStore | null = null, users = 0;

/** Ref-counted packages store shared between `PackagesPanel` and `PackagePanel`. */
export function usePackages(): PackagesStore {
  if (!activeStore) { activeScope = effectScope(true); activeStore = activeScope.run(createPackagesStore)!; }
  ++users;
  onScopeDispose(() => {
    if (--users > 0) return;
    activeScope?.stop(); activeScope = null; activeStore = null;
  }, true);
  return activeStore;
}
