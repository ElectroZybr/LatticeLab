<script lang="ts">
import { FolderTree } from "lucide-vue-next";

export const panel = { kind: "tree", group: "navigation", title: "Tree", icon: FolderTree };
</script>

<script setup lang="ts">
import { ChevronRight, Search, X } from "lucide-vue-next";
import { computed, ref } from "vue";
import {
  Select, useContextTarget, useLocale, useRowNavigation, useSelection, useTree, writeClipboardText,
  type ExportId, type LatticeValue, type NodeId,
} from "wgui";
import { useInspect } from "./inspect.ts";
import { buildTreeRows, type TreeRow } from "./treeModel.ts";

const tree = useTree();
const selection = useSelection();
const { inspectNode } = useInspect();
const { t } = useLocale("lattice-wgui", "tree");
const expanded = ref(new Map<NodeId, boolean>());
const filter = ref("");
const choiceError = ref<string | null>(null);
const panelEl = ref<HTMLElement | null>(null);
const list = ref<HTMLElement | null>(null);
const search = ref<HTMLInputElement | null>(null);
const clearButton = ref<HTMLElement | null>(null);

const needle = computed(() => filter.value.trim().toLowerCase());
const visible = computed(() => buildTreeRows(tree.nodes, expanded.value, needle.value));
const visibleIds = computed(() => visible.value.map((entry) => entry.node.id));

function clearSearch(): void { filter.value = ""; search.value?.focus(); }
function focusSearch(): boolean {
  if (!search.value) return false;
  search.value.focus({ preventScroll: true });
  search.value.select();
  return true;
}
function focusBeforeTree(): void {
  const pendingSelect = panelEl.value?.querySelector<HTMLElement>(".pending .wgui-select");
  if (pendingSelect) pendingSelect.focus({ preventScroll: true });
  else focusSearch();
}
function focusAfterSearch(): void {
  const pendingSelect = panelEl.value?.querySelector<HTMLElement>(".pending .wgui-select");
  if (pendingSelect) pendingSelect.focus({ preventScroll: true });
  else if (visible.value.length) nav.focusRow(visible.value[0]!.node.id);
}
function selectNode(id: NodeId, { focusInspector = false } = {}): void {
  inspectNode(id, undefined, list.value?.ownerDocument.defaultView, { focus: focusInspector });
  if (!focusInspector) nav.focusRow(id);
}
function toggle(row: TreeRow): void {
  expanded.value.set(row.node.id, !row.open);
  nav.focusRow(row.node.id);
}

const nav = useRowNavigation({
  panelRoot: panelEl, container: list, rowSelector: "[data-node-id]", ids: visibleIds,
  idOf: (el: HTMLElement) => Number(el.dataset.nodeId),
  selectedId: computed(() => selection.selected),
  horizontalControls: false, onExitTop: focusBeforeTree, onPanelSearch: focusSearch, fallbackFocus: focusSearch,
  onRowKeydown: (event: KeyboardEvent, { id, index, focusRow }: { id: NodeId; index: number; focusRow: (id: NodeId) => void }) => {
    const row = visible.value[index];
    if (!row) return false;
    if (event.key === "ArrowRight") {
      event.preventDefault(); event.stopPropagation();
      if (row.open) { const next = visible.value[index + 1]; if (next) focusRow(next.node.id); }
      else if (row.expandable) toggle(row);
      return true;
    }
    if (event.key === "ArrowLeft") {
      event.preventDefault(); event.stopPropagation();
      if (row.open && !needle.value) toggle(row);
      else if (row.node.depth && row.node.parent !== null) focusRow(row.node.parent);
      return true;
    }
    if (event.key === " ") {
      event.preventDefault(); event.stopPropagation();
      if (row.expandable && !needle.value) toggle(row);
      return true;
    }
    if (event.key === "Enter") {
      event.preventDefault(); event.stopPropagation();
      selectNode(id, { focusInspector: true });
      return true;
    }
    return false;
  },
});

function onSearchKeydown(event: KeyboardEvent): void {
  if (event.altKey || event.ctrlKey || event.metaKey) return;
  if (event.key === "Escape") {
    event.preventDefault(); event.stopPropagation();
    if (filter.value) filter.value = "";
    else nav.focusCurrent();
  } else if (event.key === "ArrowRight" && clearButton.value && search.value &&
    search.value.selectionStart === search.value.value.length && search.value.selectionEnd === search.value.value.length) {
    event.preventDefault(); event.stopPropagation(); clearButton.value.focus({ preventScroll: true });
  } else if (event.key === "ArrowDown" || event.key === "Enter") {
    event.preventDefault(); event.stopPropagation(); focusAfterSearch();
  }
}

function onClearKeydown(event: KeyboardEvent): void {
  if (event.altKey || event.ctrlKey || event.metaKey) return;
  if (event.key === "ArrowLeft") { event.preventDefault(); event.stopPropagation(); focusSearch(); }
  else if (event.key === "ArrowDown") { event.preventDefault(); event.stopPropagation(); focusAfterSearch(); }
}

function onPendingKeydown(event: KeyboardEvent): void {
  if (event.altKey || event.ctrlKey || event.metaKey) return;
  if (event.key === "Escape" || event.key === "ArrowUp") { event.preventDefault(); event.stopPropagation(); focusSearch(); }
  else if (event.key === "ArrowDown" && visible.value.length) { event.preventDefault(); event.stopPropagation(); nav.focusRow(visible.value[0]!.node.id); }
}

function choose(param: ExportId, value: LatticeValue): void {
  void tree.choose(param, value).then(
    () => { choiceError.value = null; },
    (failure) => { choiceError.value = typeof failure === "object" && failure && "message" in failure ? String(failure.message) : String(failure); },
  );
}

useContextTarget(list, "node", ({ target }: { target?: HTMLElement | null }) => {
  const rowEl = target?.closest<HTMLElement>("[data-node-id]");
  if (!rowEl) return null;
  const nodeId = Number(rowEl.dataset.nodeId);
  const nodePath = tree.pathOf(nodeId);
  const view = list.value?.ownerDocument.defaultView ?? globalThis.window;
  return {
    nodeId, nodePath,
    commands: { copy_path: { hidden: !nodePath, run: () => void writeClipboardText(nodePath, view) } },
  };
});
</script>

<template>
  <div ref="panelEl" class="tree-panel">
    <div class="tree-search">
      <Search :size="14" aria-hidden="true" />
      <input ref="search" v-model="filter" class="filter" :aria-label="t('search.aria')" :placeholder="t('search.placeholder')" @keydown="onSearchKeydown" />
      <button v-if="filter" ref="clearButton" type="button" :title="t('search.clear')" :aria-label="t('search.clear')" @click="clearSearch" @keydown="onClearKeydown">
        <X :size="14" aria-hidden="true" />
      </button>
    </div>
    <div v-if="tree.pending.length" class="pending">
      <label v-for="choice in tree.pending" :key="choice.param">
        <span>{{ t("pending.label", { name: choice.name }) }}</span>
        <Select :options="choice.options" :placeholder="t('pending.choose')" @update:model-value="choose(choice.param, $event)" @keydown="onPendingKeydown" />
      </label>
      <div v-if="choiceError" class="error">{{ choiceError }}</div>
    </div>
    <div ref="list" class="tree-list" role="tree" :aria-label="t('list.aria')" @pointerdown="nav.onPointerDown" @focusin="nav.onFocusIn" @keydown="nav.onKeydown">
      <div v-if="needle && !visible.length" class="wgui-panel-empty" role="status">{{ t("empty") }}</div>
      <div v-for="row in visible" :key="row.node.id" role="treeitem" class="tree-row wgui-row"
        :class="{ selected: selection.selected === row.node.id, retiring: row.node.retiring }"
        :data-node-id="row.node.id" :tabindex="row.node.id === nav.tabStop.value ? 0 : -1"
        :aria-selected="selection.selected === row.node.id" :aria-expanded="row.expandable ? row.open : undefined"
        :aria-level="row.node.depth + 1" :aria-posinset="row.position" :aria-setsize="row.count"
        :aria-label="row.label" :aria-description="row.status?.detail || row.status?.state" @click="selectNode(row.node.id)">
        <span v-for="(continued, level) in row.guides" :key="level" class="tree-guide" :class="{ continued }" aria-hidden="true" />
        <span v-if="row.node.depth" class="tree-guide elbow" :class="{ last: row.last }" aria-hidden="true" />
        <span class="tree-content">
          <button v-if="row.expandable && !needle" type="button" class="twisty wgui-ghost-btn" :class="{ open: row.open }" tabindex="-1"
            :aria-label="row.open ? t('branch.collapse') : t('branch.expand')" @mousedown.prevent @click.stop="toggle(row)">
            <ChevronRight :size="13" aria-hidden="true" />
          </button>
          <span v-else class="twisty" :class="{ open: row.open }" aria-hidden="true"><ChevronRight v-if="row.open" :size="13" /></span>
          <span class="tree-label" :title="`${row.label} #${row.node.id}`">
            <span class="type">{{ row.type }}</span><span v-if="row.name" class="name">{{ row.name }}</span><span v-if="row.implementation" class="implementation">{{ row.implementation }}</span>
          </span>
          <span v-if="row.status" class="dot" :class="row.status.state" :title="row.status.detail || row.status.state" />
        </span>
      </div>
    </div>
  </div>
</template>
