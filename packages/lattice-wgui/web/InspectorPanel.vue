<script>
import { SlidersHorizontal } from "lucide-vue-next";

export const panel = { kind: "inspector", group: "details", title: "Inspector", icon: SlidersHorizontal };
</script>

<script setup>
import { Save } from "lucide-vue-next";
import { computed, nextTick, onBeforeUnmount, ref, shallowReactive, watch } from "vue";
import { client, openContextMenu, saveFileDialog, useClient, useLocale, useRowNavigation } from "wgui";
import ActionRow from "./ActionRow.vue";
import { overrides, saveConfig } from "./config.js";
import { focusedExport, inspectNode } from "./inspect.js";
import ParamRow from "./controls/ParamRow.vue";
import { useUnitsRevision } from "./controls/units.js";
import TableSection from "./TableSection.vue";

const state = useClient();
const unitsRevision = useUnitsRevision();
const { t } = useLocale("lattice-wgui", "inspector");
const node = ref(null);
const inspector = ref(null);
const error = ref(null);
let latest = 0;
const values = shallowReactive(new Map());
const subscriptions = new Map();

watch(() => node.value?.exports, (entries) => {
  const ids = new Set(entries?.filter(({ kind }) => kind === "param").map(({ id }) => id));
  for (const [id, unsubscribe] of subscriptions) if (!ids.has(id)) {
    unsubscribe();
    subscriptions.delete(id);
    values.delete(id);
  }
  for (const id of ids) if (!subscriptions.has(id)) {
    subscriptions.set(id, client.watch(id, (value, link, referenceCount) =>
      values.set(id, { value, link, ...(referenceCount !== undefined && { referenceCount }) })));
  }
});
onBeforeUnmount(() => {
  ++latest;
  for (const unsubscribe of subscriptions.values()) unsubscribe();
});

const entries = computed(() => node.value?.exports.map((entry) => ({ ...entry, ...values.get(entry.id) })) ?? []);
const targetExport = computed(() =>
  focusedExport.value?.node === node.value?.id ? focusedExport.value?.id : undefined);

watch([focusedExport, targetExport, inspector], ([, id, element]) => {
  if (id === undefined) return;
  const row = element?.querySelector(`[data-export-id="${id}"]`);
  if (!row?.checkVisibility()) return;
  nav.focusedId.value = id;
  row.focus({ preventScroll: true });
  row.scrollIntoView({ block: "nearest", inline: "nearest" });
}, { flush: "post" });

const panel = computed(() => node.value?.type === "Panel" && entries.value.some(({ name }) => name === "group"));
const caption = computed(() => {
  if (panel.value) return entries.value.find(({ name }) => name === "kind")?.value;
  return node.value?.implementation || node.value?.type;
});
const params = computed(() => {
  const filtered = entries.value.filter((entry) => {
    if (entry.kind !== "param") return false;
    if (entry.id === targetExport.value) return true;
    if (panel.value && entry.name === "kind") return false;
    const choices = entry.rules?.choices;
    // A single already selected choice offers no operation. Links remain editable, and new alternatives reveal it.
    return entry.link || entry.referenceCount > 0 || overrides.params.has(entry.id) ||
      choices?.length !== 1 || entry.value !== choices[0];
  });
  if (!overrides.choices.size) return filtered;
  return [
    ...filtered.filter((entry) => overrides.choices.has(entry.id)),
    ...filtered.filter((entry) => !overrides.choices.has(entry.id)),
  ];
});
// A table node shows its rows as a grid; its own actions (columns, rows, set, view) are the grid's.
const table = computed(() => node.value?.table ?? null);
const tableActions = computed(() => new Set(table.value?.actions ?? []));
const actions = computed(() => entries.value.filter((entry) => entry.kind === "action" && !tableActions.value.has(entry.id)));
// Rows of the navigation: params, actions, then the rows of a table (`row:<index>`), the table last so the rest stays
// at hand above a long one.
const tableRows = ref(0);
watch(() => node.value?.id, () => { tableRows.value = 0; });
const paramIds = computed((prev) => {
  const next = params.value.map((entry) => entry.id);
  return prev && prev.length === next.length && next.every((id, i) => id === prev[i]) ? prev : next;
});
const actionIds = computed((prev) => {
  const next = actions.value.map((entry) => entry.id);
  return prev && prev.length === next.length && next.every((id, i) => id === prev[i]) ? prev : next;
});
const allExportIds = computed(() => [
  ...paramIds.value,
  ...actionIds.value,
  ...Array.from({ length: table.value ? tableRows.value : 0 }, (_, row) => `row:${row}`),
]);
const tableRowOf = (id) => (typeof id === "string" && id.startsWith("row:") ? Number(id.slice(4)) : null);
const rowSelector = "[data-export-id], [data-table-row]";

function focusSaveButton() {
  const saveButton = inspector.value?.querySelector(".inspector-save:not(:disabled)");
  if (!saveButton) return false;
  saveButton.focus({ preventScroll: true });
  return true;
}

const nav = useRowNavigation({
  panelRoot: inspector,
  container: inspector,
  rowSelector,
  ids: allExportIds,
  idOf: (el) => (el.dataset.tableRow !== undefined ? `row:${el.dataset.tableRow}` : Number(el.dataset.exportId)),
  // A table renders a row out of view once it is focused.
  revealRow: () => nextTick(),
  onExitTop: focusSaveButton,
  fallbackFocus: focusSaveButton,
});

function onInspectorFocusIn(event) {
  nav.onFocusIn(event);
  const { currentTarget: scroller, target } = event;
  if (!target.parentElement?.closest(rowSelector) || scroller.scrollWidth <= scroller.clientWidth) return;
  const left = scroller.getBoundingClientRect().left + scroller.clientLeft;
  const right = left + scroller.clientWidth;
  const control = target.getBoundingClientRect();
  if (control.left < left) scroller.scrollLeft -= left - control.left;
  else if (control.right > right) scroller.scrollLeft += control.right - right;
}

function onInspectorKeydown(event) {
  if (event.altKey || event.ctrlKey || event.metaKey) return;
  if (event.target?.classList?.contains("inspector-save")) {
    const ids = allExportIds.value;
    if (event.key === "ArrowDown" && ids.length) {
      event.preventDefault();
      event.stopPropagation();
      nav.resetSlot();
      nav.focusRow(ids[0]);
    } else if (event.key === "End" && ids.length) {
      event.preventDefault();
      event.stopPropagation();
      nav.resetSlot();
      nav.focusRow(ids.at(-1));
    }
    return;
  }
  nav.onKeydown(event);
}

const isRoot = computed(() => state.value.nodes.find((entry) => entry.id === node.value?.id)?.depth === 0);
const nodeTargets = computed(() => (node.value ? (overrides.targets.get(node.value.id) ?? []) : []));
const fileTargets = computed(() => nodeTargets.value.filter((item) => item.resource));
const sectionTarget = computed(() => nodeTargets.value.find((item) => !item.resource) ?? null);
const modifiedCount = computed(() => (node.value ? (overrides.modified.get(node.value.id) ?? 0) : 0));
const saveTitle = computed(() =>
  modifiedCount.value > 0
    ? t("save.button_modified", { count: modifiedCount.value })
    : t("save.button"),
);

const saving = ref(false);
const saveError = ref(null);

function defaultPathFor(target) {
  if (target?.defaultPath) return target.defaultPath;
  if (isRoot.value) return "user/configs/config.yaml";
  const parts = String(node.value?.path ?? "")
    .split("/")
    .slice(1)
    .flatMap((segment) => segment.split(":"))
    .filter(Boolean)
    .map((segment) => segment.toLowerCase());
  return parts.length ? `user/config/${parts.join("/")}/custom.toml` : "user/config/custom.toml";
}

function filtersFor(target) {
  if (target?.resource && target.extensions?.length) {
    const exts = target.extensions.map((ext) => String(ext).replace(/^\./, ""));
    return [{ name: `${target.name} (${exts.map((e) => `*.${e}`).join(", ")})`, extensions: exts }];
  }
  const yaml = { name: "YAML", extensions: ["yaml", "yml"] };
  const toml = { name: "TOML", extensions: ["toml"] };
  const json = { name: "JSON", extensions: ["json"] };
  return isRoot.value ? [yaml, toml, json] : [toml, yaml, json];
}

async function saveToFile(target) {
  if (!node.value) return;
  const picked = await saveFileDialog({
    title: t("save.dialog_title"),
    defaultPath: defaultPathFor(target),
    filters: filtersFor(target),
  });
  if (!picked || picked.canceled || !picked.filePath) return;
  saving.value = true;
  saveError.value = null;
  try {
    await saveConfig(node.value.id, picked.filePath, target?.section ?? null);
  } catch (failure) {
    saveError.value = failure.message;
  } finally {
    saving.value = false;
  }
}

function onSaveClick(event) {
  if (!fileTargets.value.length) {
    saveToFile(sectionTarget.value);
    return;
  }
  const button = event.currentTarget;
  const rect = button.getBoundingClientRect();
  const branchName = node.value.name || (isRoot.value ? "root" : node.value.type);
  const items = [
    ...fileTargets.value.map((target) => ({
      label: target.count > 0
        ? t("save.target_modified", { name: target.name, count: target.count })
        : target.name,
      action: () => saveToFile(target),
    })),
    "separator",
    {
      label: t("save.branch", { name: branchName }),
      action: () => saveToFile(sectionTarget.value),
    },
  ];
  openContextMenu(
    { x: rect.right, y: rect.bottom + 4, target: button },
    items,
    { label: t("save.menu") },
  );
}

watch(
  () => [state.value.selected, state.value.revision, state.value.connected, overrides.saved, unitsRevision.value],
  async ([selected, , connected]) => {
    const request = ++latest;
    if (node.value?.id !== selected) {
      node.value = null;
      error.value = null;
      saveError.value = null;
      nav.focusedId.value = null;
      nav.resetSlot();
    }
    if (selected === null || !connected) return;
    try {
      const result = await client.request("node", { id: selected });
      if (request !== latest) return;
      node.value = result;
      error.value = null;
    } catch (failure) {
      if (request !== latest) return;
      node.value = null;
      error.value = failure.message;
    }
  },
  { immediate: true },
);
</script>

<template>
  <p v-if="state.selected === null" class="wgui-panel-empty">{{ t("empty_selection") }}</p>
  <p v-else-if="error" class="wgui-panel-empty error">{{ error }}</p>
  <p v-else-if="!node" class="wgui-panel-empty">{{ t("loading") }}</p>
  <div v-else :key="node.id" ref="inspector" class="inspector wgui-panel-content" @pointerdown="nav.onPointerDown" @focusin="onInspectorFocusIn" @keydown="onInspectorKeydown">
    <header>
      <div class="inspector-head-row">
        <div class="inspector-head-title">
          <b>{{ node.name || "root" }}</b>
          <span>{{ caption }}</span>
        </div>
        <button
          v-if="overrides.available"
          type="button"
          class="inspector-save wgui-icon-btn"
          :class="{ modified: modifiedCount > 0 }"
          :title="saveTitle"
          :aria-label="saveTitle"
          :disabled="saving"
          @click="onSaveClick"
        >
          <Save :size="13" aria-hidden="true" />
        </button>
      </div>
      <code>{{ node.path }}</code>
      <p v-if="saveError" class="inspector-save-error error">{{ saveError }}</p>
    </header>
    <section v-if="params.length" class="wgui-panel-section inspector-params">
      <h4>{{ t("section.params") }}</h4>
      <ParamRow v-for="entry in params" :key="entry.id" :entry="entry"
        :tab-stop="entry.id === nav.tabStop.value"
        @navigate="inspectNode($event.node, $event.id, inspector?.ownerDocument.defaultView)" />
    </section>
    <section v-if="actions.length" class="wgui-panel-section inspector-actions">
      <h4>{{ t("section.actions") }}</h4>
      <ActionRow v-for="entry in actions" :key="entry.id" :entry="entry"
        :tab-stop="entry.id === nav.tabStop.value" />
    </section>
    <TableSection v-if="table" :node="node.id" :table="table" :focused="tableRowOf(nav.focusedId.value)"
      :tab-stop="tableRowOf(nav.tabStop.value)" @rows="tableRows = $event" />
    <p v-if="!params.length && !actions.length && !table" class="hint">{{ t("empty_exports") }}</p>
  </div>
</template>
