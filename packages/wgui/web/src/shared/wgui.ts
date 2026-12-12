// What panels of other packages use from the workspace: `import { useNode, useParam } from "wgui"`.
export type { ExportDescriptor, ExportId, LatticeValue, NodeId, PendingChoice, TreeNode } from "../../packages/lattice-sdk/src/index.ts";
export { useAction, useChildExports, useNodeExports, useParam } from "../panel/exports.ts";
export type { Action, ChildExportHandle, NodeExports, Param } from "../panel/exports.ts";
export { useChild, useNode, useNodes, useTree } from "../panel/nodes.ts";
export type { NodeFilter, NodeRef, NodeSource, TreeMirror } from "../panel/nodes.ts";
export { default as ActionButton } from "../panel/ActionButton.vue";
export { default as NodePicker } from "../panel/NodePicker.vue";
export { default as ParamField } from "../panel/param/ParamField.vue";
export { convertScalar, resolveDisplayUnit } from "../panel/param/units.ts";
export type { ParamOverrides, UnitMetadata, UnitSelection } from "../panel/param/types.ts";
export { default as ChartView } from "../panel/chart/ChartView.vue";
export type { ChartData, ChartSeriesSpec } from "../panel/chart/format.ts";
export { default as GraphView } from "../panel/graph/GraphView.vue";
export { computeTieredGridLayout, GRID_STEP, snapPositionsToGrid, svgDataUri } from "../panel/graph/layout.ts";
export type { GraphEdgeInput, GraphNodeInput, GraphPoint, GraphTheme, GraphTooltip, TieredGridOptions } from "../panel/graph/layout.ts";
export { default as TableView } from "../panel/tableView/TableView.vue";
export type { TableDescriptor, TableOverrides } from "../panel/tableView/types.ts";
export { usePanel, useSelection } from "../panel/panel.ts";
export type { PanelContext, Selection } from "../panel/panel.ts";
export { useCssTheme } from "../panel/css.ts";
export type { CssReader } from "../panel/css.ts";
export { useDataStream } from "../panel/stream.ts";
export type { PanelDataStreamOptions } from "../panel/stream.ts";
export { useTable } from "../panel/table.ts";
export type { Table, TableQuery } from "../panel/table.ts";
export { useTerminalStream } from "../panel/terminal.ts";
export type { TerminalStream, TerminalStreamOptions } from "../panel/terminal.ts";
// Shell & UI helpers shared with panels.
export { openContextMenu, readClipboardText, useContextTarget, writeClipboardText } from "../controls/contextMenu.js";
export { effectiveBind, isMac, matchesExpression, WebNavVerbs } from "../controls/keybinds.js";
export { default as FloatingPanel } from "../controls/FloatingPanel.vue";
export { default as Select } from "../controls/Select.vue";
export { useLocale } from "../locale.js";
export { default as Icon } from "../Icon.vue";
export { moveFocusWithin, usePanelFocus } from "../panelFocus.js";
export { useRowNavigation } from "../rowNavigation.js";
export { saveFileDialog } from "../dialog.js";
export function notifySystem(options: { title: string; body: string }): void {
  globalThis.window?.wguiNotify?.show?.(options);
}
// The frames of a source drawn on the GPU, with its settings over them.
export { default as FrameView } from "../FrameView.vue";
