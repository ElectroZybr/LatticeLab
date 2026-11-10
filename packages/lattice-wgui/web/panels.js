// The panels of the Lattice tree: what Wgui shows of any runtime, with no package of the project behind it.
import InspectorPanel, { panel as inspector } from "./InspectorPanel.vue";
import TreePanel, { panel as tree } from "./TreePanel.vue";

export const panels = [
  { ...tree, view: TreePanel },
  { ...inspector, view: InspectorPanel },
];
