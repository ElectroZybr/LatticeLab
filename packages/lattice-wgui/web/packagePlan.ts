import type { PackageInfo } from "./packages.ts";

export interface PackagePlan {
  effective: Map<string, boolean>;
  toDisable: string[];
  toEnable: string[];
  needsRestart: boolean;
}

/** Updates staged toggles while pruning contradicting transitive dependencies. */
export function applyStagedToggle(
  items: readonly PackageInfo[],
  current: ReadonlyMap<string, boolean>,
  pkg: PackageInfo,
  target: boolean,
): Map<string, boolean> {
  const byId = new Map(items.map((p) => [p.id, p]));
  const next = new Map(current);
  const visited = new Set<string>([pkg.id]);
  const queue: string[] = [pkg.id];
  while (queue.length) {
    const row = byId.get(queue.shift()!);
    if (!row) continue;
    const neighbors = target ? (row.dependencies ?? []).map((d) => d.id) : (row.requiredBy ?? []);
    for (const depId of neighbors) {
      if (visited.has(depId)) continue;
      visited.add(depId);
      if (next.get(depId) === !target) next.delete(depId);
      queue.push(depId);
    }
  }
  if (target === pkg.enabled) next.delete(pkg.id);
  else next.set(pkg.id, target);
  return next;
}

/** Computes transitive cascade and topological apply order for staged package toggles. */
export function computePackagePlan(items: readonly PackageInfo[], staged: ReadonlyMap<string, boolean>): PackagePlan {
  const byId = new Map(items.map((p) => [p.id, p]));
  const effective = new Map(items.map((p) => [p.id, p.enabled]));
  const qOff: string[] = [];
  const qOn: string[] = [];
  for (const [id, want] of staged) {
    if (!byId.has(id) || effective.get(id) === want) continue;
    effective.set(id, want);
    (want ? qOn : qOff).push(id);
  }
  while (qOff.length) {
    const cur = byId.get(qOff.shift()!);
    for (const dep of cur?.requiredBy ?? []) {
      if (effective.get(dep) === true) { effective.set(dep, false); qOff.push(dep); }
    }
  }
  while (qOn.length) {
    const cur = byId.get(qOn.shift()!);
    for (const dep of cur?.dependencies ?? []) {
      if (effective.get(dep.id) === false) { effective.set(dep.id, true); qOn.push(dep.id); }
    }
  }
  const visited = new Set<string>();
  const toDisable: string[] = [];
  const toEnable: string[] = [];
  let needsRestart = false;
  const dfs = (id: string, enabling: boolean): void => {
    if (visited.has(id)) return;
    visited.add(id);
    const pkg = byId.get(id);
    if (!pkg) return;
    const nextIds = enabling ? (pkg.dependencies ?? []).map((d) => d.id) : (pkg.requiredBy ?? []);
    for (const nextId of nextIds) {
      const target = byId.get(nextId);
      if (target && target.enabled !== effective.get(nextId) && effective.get(nextId) === enabling) dfs(nextId, enabling);
    }
    if (pkg.lifecycle === "restart") needsRestart = true;
    (enabling ? toEnable : toDisable).push(id);
  };
  for (const p of items) {
    if (p.enabled && effective.get(p.id) === false) dfs(p.id, false);
    if (!p.enabled && effective.get(p.id) === true) dfs(p.id, true);
  }
  return { effective, toDisable, toEnable, needsRestart };
}
