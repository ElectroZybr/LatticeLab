import { nextTick, shallowRef, watch } from "vue";
import { useAction, useNode, useSelection, type ExportId, type NodeId } from "wgui";

export interface FocusedExport {
  node: NodeId;
  id: ExportId;
}

const focusedExport = shallowRef<FocusedExport | null>(null);

export function useInspect() {
  const selection = useSelection();
  const showPanel = useAction(useNode({ type: "Workspace" }), "show_panel");
  watch(() => selection.selected, (node) => {
    if (focusedExport.value?.node !== node) focusedExport.value = null;
  });

  function inspectNode(
    node: NodeId | null | undefined,
    id?: ExportId,
    target?: Window | null,
    { focus = false }: { focus?: boolean } = {},
  ): void {
    if (node == null) return;
    focusedExport.value = id === undefined ? null : { node, id };
    selection.select(node);
    const shouldFocus = focus || id !== undefined;
    void showPanel.invoke("inspector", "details", "").then(([panelId]) => {
      if (!shouldFocus || typeof panelId !== "string") return;
      void nextTick(() => {
        const doc = target?.document ?? globalThis.document;
        doc?.querySelector<HTMLElement>(`.wgui-panel[data-wgui-panel-id="${CSS.escape(panelId)}"]`)?.focus({ preventScroll: true });
      });
    }, () => {});
  }

  return { focusedExport, inspectNode };
}
