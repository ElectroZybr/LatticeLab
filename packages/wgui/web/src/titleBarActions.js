export function actionAvailable(enabledBy, value) {
  return enabledBy === undefined || value === true || (typeof value === "number" && value > 0);
}

export function resolveActionArgs(args, context = {}) {
  if (!Array.isArray(args) || !args.length) return [];
  const replacements = {
    $window: context.windowName ?? "",
    $group: context.groupName ?? "",
    $panel: context.panelName ?? "",
    $kind: context.panelKind ?? "",
    $selected: context.selected ?? "",
    $selectedPath: context.selectedPath ?? "",
    $exportPath: context.exportPath ?? "",
    $axisPath: context.axisPath ?? "",
    $exportId: context.exportId ?? "",
    $exportName: context.exportName ?? "",
    $nodePath: context.nodePath ?? "",
    $nodeId: context.nodeId ?? "",
  };
  return args.map((arg) => (typeof arg === "string" && Object.hasOwn(replacements, arg) ? replacements[arg] : arg));
}

function resolveZoneItem(item, widgetRegistry) {
  if (!item) return [];
  if (item.kind === "widget") {
    const widget = widgetRegistry?.[item.id];
    return widget ? [{ ...widget, id: item.id, kind: "widget", widgetKind: widget.kind }] : [];
  }
  return [item];
}

export function collectBarWidgets(titleBar) {
  if (!titleBar?.zones) return [];
  const zones = titleBar.zones;
  return [...(zones.left ?? []), ...(zones.center ?? []), ...(zones.right ?? [])]
    .filter((item) => item?.kind === "widget")
    .map((item) => ({
      id: item.id,
      implementation: item.implementation,
      web: item.web,
      kind: item.widgetKind,
    }));
}

export function resolveTitleBar(titleBar, widgetRegistry = {}) {
  if (!titleBar?.zones) return null;
  const left = (titleBar.zones.left ?? []).flatMap((item) => resolveZoneItem(item, widgetRegistry));
  const center = (titleBar.zones.center ?? []).flatMap((item) => resolveZoneItem(item, widgetRegistry));
  const right = (titleBar.zones.right ?? []).flatMap((item) => resolveZoneItem(item, widgetRegistry));
  const hasItems = left.length > 0 || center.length > 0 || right.length > 0;
  return hasItems ? { zones: { left, center, right }, hasItems } : null;
}

export function combineWindowTitleBar(ownBar, defaultBar, includeDefaults = true) {
  const own = ownBar?.zones ?? { left: [], center: [], right: [] };
  const defaults = includeDefaults && defaultBar ? defaultBar.zones : { left: [], center: [], right: [] };
  const zones = {
    left: [...defaults.left, ...own.left],
    center: [...own.center, ...defaults.center],
    right: [...own.right, ...defaults.right],
  };
  const hasItems = zones.left.length > 0 || zones.center.length > 0 || zones.right.length > 0;
  return hasItems ? { zones, hasItems } : null;
}
