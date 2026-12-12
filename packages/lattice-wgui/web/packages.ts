// Shared ref-counted state and runtime actions for the package list and package details panels.
import { effectScope, onScopeDispose, shallowReactive, watch, type EffectScope } from "vue";
import {
  useAction, useChildExports, useLocale, useNode, useTree,
  type ChildExportHandle, type NodeId,
} from "wgui";
import { useConfigOverrides } from "./config.ts";

export interface PackageDependency { id: string; requirement?: string; }
export interface PackageInstance { node: NodeId; path: string; host?: boolean; }
export interface PackageImplementation { api: string; name: string; }

export interface PackageInfo {
  id: string;
  name?: string; version?: string; description?: string; author?: string;
  license?: string; homepage?: string; path?: string; kernelApi?: string;
  status: string; reason?: string; enabled: boolean; hasLibrary?: boolean; pendingRestart?: boolean;
  dependencies?: PackageDependency[]; requiredBy?: string[];
  instances?: PackageInstance[]; implementations?: PackageImplementation[];
}

export interface PackageActionError { message: string; canCascade: boolean; canRecursive: boolean; }

const errorText = (failure: unknown): string =>
  (typeof failure === "object" && failure !== null && "message" in failure ? String(failure.message) : String(failure));

export function statusKind(status: string): "active" | "disabled" | "busy" | "error" {
  if (status === "loaded") return "active";
  if (status === "disabled" || status === "non_checked" || status === "valid" || status === "queued") return "disabled";
  if (status === "unloading") return "busy";
  return "error";
}

export function dotClass(status: string): string {
  const kind = statusKind(status);
  return kind === "active" ? "" : kind === "busy" ? "connecting" : kind === "disabled" ? "offline" : "failed";
}

function createPackagesStore() {
  const { overrides, revert } = useConfigOverrides();
  const { t } = useLocale("lattice-wgui", "packages");
  const tree = useTree();
  const host = useNode({ type: "Packages" });
  const listAction = useAction(host, "list");
  const enableAction = useAction(host, "enable");
  const disableAction = useAction(host, "disable");
  const rescanAction = useAction(host, "rescan");
  const showPanel = useAction(useNode({ type: "Workspace" }), "show_panel");
  const enabledExports = useChildExports(host, { type: "Package" }, "param", "enabled");

  const state = shallowReactive({
    items: [] as PackageInfo[],
    loading: false,
    scanning: false,
    panelError: null as string | null,
    selectedId: null as string | null,
    packagesNodeId: null as NodeId | null,
    enabledParams: new Map<string, ChildExportHandle>() as ReadonlyMap<string, ChildExportHandle>,
    busy: new Set<string>(),
    itemErrors: new Map<string, PackageActionError>(),
    focusRequest: null as { id: string; seq: number } | null,
    previewRevertId: null as string | null,
  });

  watch(enabledExports, (map) => { state.enabledParams = map; }, { immediate: true });
  let latest = 0, focusSeq = 0;

  const statusLabel = (status: string): string => {
    const known = ["loaded", "disabled", "unloading", "missing_dependency", "incompatible_version", "dependency_cycle", "failed"];
    return known.includes(status) ? t(`status.${status}`) : status;
  };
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

  function setBusy(id: string, active: boolean): void {
    const next = new Set(state.busy);
    if (active) next.add(id); else next.delete(id);
    state.busy = next;
  }
  function setError(id: string, info: PackageActionError | null): void {
    const next = new Map(state.itemErrors);
    if (info) next.set(id, info); else next.delete(id);
    state.itemErrors = next;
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
    } catch (failure) {
      if (request === latest) state.panelError = errorText(failure);
    } finally {
      if (request === latest) state.loading = false;
    }
  }

  async function toggleEnabled(pkg: PackageInfo, target: boolean): Promise<void> {
    setBusy(pkg.id, true); setError(pkg.id, null);
    try {
      const entry = state.enabledParams.get(pkg.id);
      if (entry) await entry.set(target);
      else if (target && enableAction.ready) await enableAction.invoke(pkg.id, false);
      else if (!target && disableAction.ready) await disableAction.invoke(pkg.id, false);
      await refreshPackages();
    } catch (failure) {
      setError(pkg.id, {
        message: errorText(failure),
        canCascade: !target && Boolean(pkg.requiredBy?.length) && disableAction.ready,
        canRecursive: target && Boolean(pkg.dependencies?.length) && enableAction.ready,
      });
      selectPackage(pkg.id, { reveal: true });
    } finally { setBusy(pkg.id, false); }
  }

  async function runWithDeps(pkg: PackageInfo, enable: boolean): Promise<void> {
    const action = enable ? enableAction : disableAction;
    if (!action.ready) return;
    setBusy(pkg.id, true); setError(pkg.id, null);
    try { await action.invoke(pkg.id, true); await refreshPackages(); }
    catch (failure) { setError(pkg.id, { message: errorText(failure), canCascade: false, canRecursive: false }); }
    finally { setBusy(pkg.id, false); }
  }

  async function revertEnabled(pkg: PackageInfo): Promise<void> {
    const entry = state.enabledParams.get(pkg.id);
    if (!entry) return;
    if (state.previewRevertId === pkg.id) state.previewRevertId = null;
    setBusy(pkg.id, true); setError(pkg.id, null);
    try {
      await revert(entry.exportId);
      if (state.previewRevertId === pkg.id) state.previewRevertId = null;
      await refreshPackages();
    } catch (failure) { setError(pkg.id, { message: errorText(failure), canCascade: false, canRecursive: false }); }
    finally { setBusy(pkg.id, false); }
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
    state, statusLabel, packageById, isOverridden, configuredEnabled,
    selectPackage, focusPackage, refreshPackages, toggleEnabled, runWithDeps, revertEnabled, rescanPackages,
  };
}

export type PackagesStore = ReturnType<typeof createPackagesStore>;

let activeScope: EffectScope | null = null;
let activeStore: PackagesStore | null = null;
let users = 0;

/** Ref-counted packages store shared between `PackagesPanel` and `PackagePanel`. */
export function usePackages(): PackagesStore {
  if (!activeStore) {
    activeScope = effectScope(true);
    activeStore = activeScope.run(createPackagesStore)!;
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
