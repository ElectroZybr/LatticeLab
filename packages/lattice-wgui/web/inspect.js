import { shallowRef, watch } from "vue";
import { client, revealPanel, useClient } from "wgui";

export const focusedExport = shallowRef(null);
const state = useClient();

watch(() => state.value.selected, (node) => {
  if (focusedExport.value?.node !== node) focusedExport.value = null;
});

export function inspectNode(node, id, target, { focus = false } = {}) {
  if (node == null) return;
  focusedExport.value = id === undefined ? null : { node, id };
  client.select(node);
  revealPanel("inspector", { target, focus: focus || id !== undefined });
}
