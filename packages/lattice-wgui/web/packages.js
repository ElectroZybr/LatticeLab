// Shared state and runtime actions for the package list and package details panels.
import { reactive } from "vue";
import { client, revealPanel, useLocale } from "wgui";
import { overrides, revert } from "./config.js";

const { t } = useLocale("lattice-wgui", "packages");

export const packagesState = reactive({
  items: [],
  loading: false,
  scanning: false,
  panelError: null,
  selectedId: null,
  packagesNodeId: null,
  enabledParams: new Map(), // package id -> { nodeId, exportId }
  busy: new Set(),
  itemErrors: new Map(), // package id -> { message, canCascade, canRecursive }
  focusRequest: null, // { id, seq }
  previewRevertId: null,
});

let hostActions = {};
let latest = 0;
let focusSeq = 0;
let lastConnected = null;
let lastRevision = null;

export const hasPackageAction = (name) => hostActions[name] !== undefined;

export function statusKind(status) {
  if (status === "loaded") return "active";
  if (status === "disabled" || status === "non_checked" || status === "valid" || status === "queued") return "disabled";
  if (status === "unloading") return "busy";
  return "error";
}

export function dotClass(status) {
  const kind = statusKind(status);
  if (kind === "active") return "";
  if (kind === "busy") return "connecting";
  if (kind === "disabled") return "offline";
  return "failed";
}

export function statusLabel(status) {
  switch (status) {
    case "loaded": return t("status.loaded");
    case "disabled": return t("status.disabled");
    case "unloading": return t("status.unloading");
    case "missing_dependency": return t("status.missing_dependency");
    case "incompatible_version": return t("status.incompatible_version");
    case "dependency_cycle": return t("status.dependency_cycle");
    case "failed": return t("status.failed");
    default: return status;
  }
}

export function serviceDotClass(serviceState) {
  if (serviceState === "up") return "";
  if (serviceState === "connecting" || serviceState === "stalled") return "connecting";
  if (serviceState === "failed" || serviceState === "lost") return "failed";
  return "offline";
}

export function packageById(id) {
  if (!id) return null;
  return packagesState.items.find((pkg) => pkg.id === id) ?? null;
}

export function isOverridden(id) {
  const entry = packagesState.enabledParams.get(id);
  return Boolean(entry && overrides.params.has(entry.exportId));
}

export function configuredEnabled(id) {
  const entry = packagesState.enabledParams.get(id);
  if (!entry || !overrides.params.has(entry.exportId)) return null;
  return Boolean(overrides.params.get(entry.exportId));
}

export function selectPackage(id, { reveal = true, focus = false } = {}) {
  packagesState.selectedId = id;
  if (reveal && id) revealPanel("package", { focus });
}

export function focusPackage(id) {
  packagesState.selectedId = id;
  packagesState.focusRequest = { id, seq: ++focusSeq };
  revealPanel("package");
}

function setBusy(id, active) {
  const next = new Set(packagesState.busy);
  if (active) next.add(id);
  else next.delete(id);
  packagesState.busy = next;
}

function setError(id, info) {
  const next = new Map(packagesState.itemErrors);
  if (info) next.set(id, info);
  else next.delete(id);
  packagesState.itemErrors = next;
}

async function loadEnabledExports(rootId, request) {
  const { nodes } = client.getState();
  const children = nodes.filter((n) => n.parent === rootId && n.type === "Package");
  const next = new Map();
  await Promise.all(children.map(async (child) => {
    const info = await client.request("node", { id: child.id }).catch(() => null);
    const param = info?.exports?.find((e) => e.kind === "param" && e.name === "enabled");
    if (param) next.set(child.name, { nodeId: child.id, exportId: param.id });
  }));
  if (request === latest) packagesState.enabledParams = next;
}

export async function refreshPackages() {
  const request = ++latest;
  const { connected, nodes } = client.getState();
  if (!connected) {
    packagesState.items = [];
    packagesState.packagesNodeId = null;
    hostActions = {};
    packagesState.enabledParams = new Map();
    return;
  }
  const host = nodes.find((n) => n.type === "Packages" && n.depth === 1);
  if (!host) {
    packagesState.packagesNodeId = null;
    hostActions = {};
    packagesState.items = [];
    return;
  }
  packagesState.loading = packagesState.items.length === 0;
  try {
    if (packagesState.packagesNodeId !== host.id || !hasPackageAction("list")) {
      const hostNode = await client.request("node", { id: host.id });
      if (request !== latest) return;
      packagesState.packagesNodeId = host.id;
      hostActions = {};
      for (const entry of hostNode.exports)
        if (entry.kind === "action") hostActions[entry.name] = entry.id;
    }
    if (!hasPackageAction("list")) return;
    const [[list]] = await Promise.all([
      client.request("invoke", { id: hostActions.list, args: [] }),
      loadEnabledExports(host.id, request),
    ]);
    if (request !== latest) return;
    packagesState.items = Array.isArray(list) ? list : [];
    packagesState.panelError = null;
    if (packagesState.selectedId && !packagesState.items.some((pkg) => pkg.id === packagesState.selectedId))
      packagesState.selectedId = null;
  } catch (failure) {
    if (request !== latest) return;
    packagesState.panelError = failure.message;
  } finally {
    if (request === latest) packagesState.loading = false;
  }
}

export async function toggleEnabled(pkg, target) {
  setBusy(pkg.id, true);
  setError(pkg.id, null);
  try {
    const entry = packagesState.enabledParams.get(pkg.id);
    if (entry) {
      // Writing the node param records the user override in Serialization automatically.
      await client.request("set", { id: entry.exportId, value: target });
    } else if (target && hasPackageAction("enable")) {
      await client.request("invoke", { id: hostActions.enable, args: [pkg.id, false] });
    } else if (!target && hasPackageAction("disable")) {
      await client.request("invoke", { id: hostActions.disable, args: [pkg.id, false] });
    }
    await refreshPackages();
  } catch (failure) {
    const canCascade = !target && pkg.requiredBy?.length > 0 && hasPackageAction("disable");
    const canRecursive = target && pkg.dependencies?.length > 0 && hasPackageAction("enable");
    setError(pkg.id, { message: failure.message, canCascade, canRecursive });
    // Surface the error and its cascade/recursive actions in the details panel.
    selectPackage(pkg.id, { reveal: true });
  } finally {
    setBusy(pkg.id, false);
  }
}

export async function runWithDeps(pkg, enable) {
  const action = enable ? hostActions.enable : hostActions.disable;
  if (action === undefined) return;
  setBusy(pkg.id, true);
  setError(pkg.id, null);
  try {
    await client.request("invoke", { id: action, args: [pkg.id, true] });
    await refreshPackages();
  } catch (failure) {
    setError(pkg.id, { message: failure.message, canCascade: false, canRecursive: false });
  } finally {
    setBusy(pkg.id, false);
  }
}

export async function revertEnabled(pkg) {
  const entry = packagesState.enabledParams.get(pkg.id);
  if (!entry) return;
  if (packagesState.previewRevertId === pkg.id) packagesState.previewRevertId = null;
  setBusy(pkg.id, true);
  setError(pkg.id, null);
  try {
    await revert(entry.exportId);
    if (packagesState.previewRevertId === pkg.id) packagesState.previewRevertId = null;
    await refreshPackages();
  } catch (failure) {
    setError(pkg.id, { message: failure.message, canCascade: false, canRecursive: false });
  } finally {
    setBusy(pkg.id, false);
  }
}

export async function rescanPackages() {
  if (!hasPackageAction("rescan") || packagesState.scanning) return;
  packagesState.scanning = true;
  packagesState.panelError = null;
  try {
    await client.request("invoke", { id: hostActions.rescan, args: [] });
    await refreshPackages();
  } catch (failure) {
    packagesState.panelError = failure.message;
  } finally {
    packagesState.scanning = false;
  }
}

function followRuntime() {
  const { connected, revision } = client.getState();
  if (connected === lastConnected && revision === lastRevision) return;
  lastConnected = connected;
  lastRevision = revision;
  refreshPackages();
}

client.subscribe(followRuntime);
followRuntime();
