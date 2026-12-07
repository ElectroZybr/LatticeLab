// The panels of the Lattice tree: what Wgui shows of any runtime, with no package of the project behind it.
import InspectorPanel, { panel as inspector } from "./InspectorPanel.vue";
import PackagePanel, { panel as pkg } from "./PackagePanel.vue";
import PackagesPanel, { panel as packages } from "./PackagesPanel.vue";
import TreePanel, { panel as tree } from "./TreePanel.vue";
import TreeSearch from "./TreeSearch.vue";

export const panels = [
  { ...tree, view: TreePanel },
  { ...inspector, view: InspectorPanel },
  { ...packages, view: PackagesPanel },
  { ...pkg, view: PackagePanel },
];

export const titleBarWidgets = [
  { kind: "tree-search", view: TreeSearch },
];
