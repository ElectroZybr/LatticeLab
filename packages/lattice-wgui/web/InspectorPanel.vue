<script lang="ts">
import { SlidersHorizontal } from "lucide-vue-next";

export const panel = { kind: "inspector", group: "details", title: "Inspector", icon: SlidersHorizontal };
</script>

<script setup lang="ts">
import { Save } from "lucide-vue-next";
import { computed, nextTick, ref, watch } from "vue";
import {
  ActionButton, openContextMenu, ParamField, saveFileDialog, TableView,
  useLocale, useNode, useNodeExports, useParam, useRowNavigation, useSelection, useTree,
  type ExportId, type TableDescriptor,
} from "wgui";
import { defaultSavePath, saveFileFilters, useConfigOverrides, type SaveTarget } from "./config.ts";
import { useInspect } from "./inspect.ts";

const selection = useSelection();
const tree = useTree();
const { focusedExport, inspectNode } = useInspect();
const { overrides, paramOverrides, tableOverrides, saveConfig } = useConfigOverrides();
const unitsRevision = useParam<number>(useNode({ type: "Units" }), "revision");
const { t } = useLocale("lattice-wgui", "inspector");
const inspected = useNodeExports(() => selection.selected, () => [overrides.saved, unitsRevision.value ?? 0]);

const inspector = ref<HTMLElement | null>(null);
const tableRows = ref<Record<ExportId, number>>({});
const saving = ref(false);
const saveError = ref<string | null>(null);
const rowSelector = "[data-export-id], [data-table-row]";

const node = computed(() => inspected.node);
const entries = computed(() => inspected.entries);
const targetExport = computed(() => (focusedExport.value?.node === node.value?.id ? focusedExport.value?.id : undefined));
const isPanel = computed(() => node.value?.type === "Panel" && entries.value.some(({ name }) => name === "group"));
const caption = computed(() =>
  isPanel.value ? String(entries.value.find(({ name }) => name === "kind")?.value ?? "") : (node.value?.implementation || node.value?.type));

const params = computed(() => {
  const filtered = entries.value.filter((entry) => {
    if (entry.kind !== "param") return false;
    if (entry.id === targetExport.value) return true;
    if (isPanel.value && entry.name === "kind") return false;
    const choices = entry.rules?.choices;
    return Boolean(entry.link || (entry.referenceCount ?? 0) > 0 || overrides.params.has(entry.id) ||
      choices?.length !== 1 || entry.value !== choices[0]);
  });
  return overrides.choices.size
    ? [...filtered.filter((e) => overrides.choices.has(e.id)), ...filtered.filter((e) => !overrides.choices.has(e.id))]
    : filtered;
});

const tables = computed<TableDescriptor[]>(() => node.value?.tables ?? []);
const tableActions = computed(() => new Set<ExportId>(tables.value.flatMap((tbl) =>
  Array.isArray(tbl.actions) ? tbl.actions : Object.values(tbl.actions ?? {}))));
const actions = computed(() => entries.value.filter((e) => e.kind === "action" && !tableActions.value.has(e.id)));

const paramIds = computed((prev?: ExportId[]) => {
  const next = params.value.map((e) => e.id);
  return prev && prev.length === next.length && next.every((id, i) => id === prev[i]) ? prev : next;
});
const actionIds = computed((prev?: ExportId[]) => {
  const next = actions.value.map((e) => e.id);
  return prev && prev.length === next.length && next.every((id, i) => id === prev[i]) ? prev : next;
});
const allExportIds = computed<Array<ExportId | string>>(() => [
  ...paramIds.value, ...actionIds.value,
  ...tables.value.flatMap((tbl) => Array.from({ length: tableRows.value[tbl.id] ?? 0 }, (_, row) => `row:${tbl.id}:${row}`)),
]);
const tableRowOf = (tableId: ExportId, id: unknown): number | null => {
  const prefix = `row:${tableId}:`;
  return typeof id === "string" && id.startsWith(prefix) ? Number(id.slice(prefix.length)) : null;
};

function focusSaveButton(): boolean {
  const btn = inspector.value?.querySelector<HTMLElement>(".inspector-save:not(:disabled)");
  if (!btn) return false;
  btn.focus({ preventScroll: true });
  return true;
}

const nav = useRowNavigation({
  panelRoot: inspector, container: inspector, rowSelector, ids: allExportIds,
  idOf: (el: HTMLElement) => (el.dataset.tableRow !== undefined ? `row:${el.closest<HTMLElement>("[data-table-id]")?.dataset.tableId ?? 0}:${el.dataset.tableRow}` : Number(el.dataset.exportId)),
  revealRow: () => nextTick(), onExitTop: focusSaveButton, fallbackFocus: focusSaveButton,
});

watch(() => selection.selected, () => { saveError.value = null; nav.focusedId.value = null; nav.resetSlot(); });
watch(() => node.value?.id, () => { tableRows.value = {}; });
watch([focusedExport, targetExport, inspector], ([, id, element]) => {
  if (id === undefined) return;
  const row = element?.querySelector<HTMLElement>(`[data-export-id="${id}"]`);
  if (!row?.checkVisibility()) return;
  nav.focusedId.value = id;
  row.focus({ preventScroll: true });
  row.scrollIntoView({ block: "nearest", inline: "nearest" });
}, { flush: "post" });

function onInspectorFocusIn(event: FocusEvent): void {
  nav.onFocusIn(event);
  const scroller = event.currentTarget as HTMLElement | null;
  const target = event.target as HTMLElement | null;
  if (!scroller || !target?.parentElement?.closest(rowSelector) || scroller.scrollWidth <= scroller.clientWidth) return;
  const left = scroller.getBoundingClientRect().left + scroller.clientLeft;
  const control = target.getBoundingClientRect();
  if (control.left < left) scroller.scrollLeft -= left - control.left;
  else if (control.right > left + scroller.clientWidth) scroller.scrollLeft += control.right - (left + scroller.clientWidth);
}

function onInspectorKeydown(event: KeyboardEvent): void {
  if (event.altKey || event.ctrlKey || event.metaKey) return;
  if ((event.target as HTMLElement | null)?.classList?.contains("inspector-save")) {
    const ids = allExportIds.value;
    if ((event.key === "ArrowDown" || event.key === "End") && ids.length) {
      event.preventDefault(); event.stopPropagation(); nav.resetSlot();
      nav.focusRow(event.key === "ArrowDown" ? ids[0] : ids.at(-1));
    }
    return;
  }
  nav.onKeydown(event);
}

const isRoot = computed(() => tree.nodes.find((entry) => entry.id === node.value?.id)?.depth === 0);
const nodeTargets = computed(() => (node.value ? (overrides.targets.get(node.value.id) ?? []) : []));
const fileTargets = computed(() => nodeTargets.value.filter((item) => item.resource));
const sectionTarget = computed(() => nodeTargets.value.find((item) => !item.resource) ?? null);
const modifiedCount = computed(() => (node.value ? (overrides.modified.get(node.value.id) ?? 0) : 0));
const saveTitle = computed(() => (modifiedCount.value > 0 ? t("save.button_modified", { count: modifiedCount.value }) : t("save.button")));

async function saveToFile(target: SaveTarget | null): Promise<void> {
  if (!node.value) return;
  const picked = await saveFileDialog({
    title: t("save.dialog_title"),
    defaultPath: defaultSavePath(node.value.path, isRoot.value, target),
    filters: saveFileFilters(isRoot.value, target),
  });
  if (!picked || picked.canceled || !picked.filePath) return;
  saving.value = true; saveError.value = null;
  try { await saveConfig(node.value.id, picked.filePath, target?.section ?? null); }
  catch (failure) { saveError.value = typeof failure === "object" && failure && "message" in failure ? String(failure.message) : String(failure); }
  finally { saving.value = false; }
}

function onSaveClick(event: MouseEvent): void {
  if (!fileTargets.value.length) { void saveToFile(sectionTarget.value); return; }
  const button = event.currentTarget as HTMLElement;
  const rect = button.getBoundingClientRect();
  const branchName = node.value?.name || (isRoot.value ? "root" : node.value?.type);
  const items = [
    ...fileTargets.value.map((target) => ({
      label: target.count > 0 ? t("save.target_modified", { name: target.name, count: target.count }) : target.name,
      action: () => void saveToFile(target),
    })),
    "separator",
    { label: t("save.branch", { name: branchName }), action: () => void saveToFile(sectionTarget.value) },
  ];
  openContextMenu({ x: rect.right, y: rect.bottom + 4, target: button }, items, { label: t("save.menu") });
}
</script>

<template>
  <p v-if="selection.selected === null" class="wgui-panel-empty">{{ t("empty_selection") }}</p>
  <p v-else-if="inspected.error" class="wgui-panel-empty error">{{ inspected.error }}</p>
  <p v-else-if="!node" class="wgui-panel-empty">{{ t("loading") }}</p>
  <div v-else :key="node.id" ref="inspector" class="inspector wgui-panel-content" @pointerdown="nav.onPointerDown" @focusin="onInspectorFocusIn" @keydown="onInspectorKeydown">
    <header>
      <div class="inspector-head-row">
        <div class="inspector-head-title"><b>{{ node.name || "root" }}</b><span>{{ caption }}</span></div>
        <button v-if="overrides.available" type="button" class="inspector-save wgui-icon-btn" :class="{ modified: modifiedCount > 0 }"
          :title="saveTitle" :aria-label="saveTitle" :disabled="saving" @click="onSaveClick"><Save :size="13" aria-hidden="true" /></button>
      </div>
      <code>{{ node.path }}</code>
      <p v-if="saveError" class="inspector-save-error error">{{ saveError }}</p>
    </header>
    <section v-if="params.length" class="wgui-panel-section wgui-field-grid inspector-params">
      <h4>{{ t("section.params") }}</h4>
      <ParamField v-for="entry in params" :key="entry.id" :entry="entry" :overrides="paramOverrides" :tab-stop="entry.id === nav.tabStop.value"
        @navigate="inspectNode($event.node, $event.id, inspector?.ownerDocument.defaultView)" />
    </section>
    <section v-if="actions.length" class="wgui-panel-section wgui-field-grid inspector-actions">
      <h4>{{ t("section.actions") }}</h4>
      <ActionButton v-for="entry in actions" :key="entry.id" :entry="entry" :tab-stop="entry.id === nav.tabStop.value" />
    </section>
    <TableView v-for="tbl in tables" :key="tbl.id" :data-table-id="tbl.id" :table="tbl" :overrides="tableOverrides"
      :focused="tableRowOf(tbl.id, nav.focusedId.value)" :tab-stop="tableRowOf(tbl.id, nav.tabStop.value)"
      @rows="tableRows = { ...tableRows, [tbl.id]: $event }" />
    <p v-if="!params.length && !actions.length && !tables.length" class="hint">{{ t("empty_exports") }}</p>
  </div>
</template>
