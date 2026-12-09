<script>
import { ChevronRight, FolderTree, Search, X } from "lucide-vue-next";

export const panel = { kind: "tree", group: "navigation", title: "Tree", icon: FolderTree };
</script>

<script setup>
import { computed, ref } from "vue";
import { client, Select, useClient, useContextTarget, useLocale, useRowNavigation, writeClipboardText } from "wgui";
import { inspectNode } from "./inspect.js";

const state = useClient();
const { t } = useLocale("lattice-wgui", "tree");
const expanded = ref(new Map());
const filter = ref("");
const choiceError = ref(null);
const panelEl = ref(null);
const list = ref(null);
const search = ref(null);
const clearButton = ref(null);

const needle = computed(() => filter.value.trim().toLowerCase());
const entries = computed(() => state.value.nodes.map((node) => {
  const type = node.type || node.name || "root";
  const name = node.type && node.name ? `:${node.name}` : "";
  const implementation = node.implementation && node.implementation !== node.type ? `::${node.implementation}` : "";
  const label = type + name + implementation;
  const searchText = `${label} ${node.name} ${node.type} ${node.implementation} #${node.id}`.toLowerCase();
  return { node, type, name, implementation, label, searchText };
}));

function matchingEntries(entries, needle) {
  if (!needle) return entries;
  const byId = new Map(entries.map((entry) => [entry.node.id, entry.node]));
  const included = new Set();
  for (const entry of entries) {
    if (!entry.searchText.includes(needle)) continue;
    for (let node = entry.node; node && !included.has(node.id); node = byId.get(node.parent)) {
      included.add(node.id);
    }
  }
  return entries.filter(({ node }) => included.has(node.id));
}

const visible = computed(() => {
  const children = new Map();
  for (const entry of matchingEntries(entries.value, needle.value)) {
    const parent = entry.node.depth ? entry.node.parent : null;
    if (!children.has(parent)) children.set(parent, []);
    children.get(parent).push(entry);
  }
  const rows = [];
  function append(siblings, guides) {
    siblings.forEach((entry, index) => {
      const { id, depth } = entry.node;
      const descendants = children.get(id);
      const open = Boolean(descendants && (needle.value || (expanded.value.get(id) ?? (depth === 0))));
      const last = index + 1 === siblings.length;
      rows.push({ ...entry, guides, open, last, expandable: Boolean(descendants), position: index + 1, count: siblings.length });
      if (open) append(descendants, depth ? [...guides, !last] : guides);
    });
  }
  append(children.get(null) ?? [], []);
  return rows;
});
const visibleIds = computed(() => visible.value.map((entry) => entry.node.id));

function clearSearch() {
  filter.value = "";
  search.value?.focus();
}

function focusSearch() {
  if (!search.value) return false;
  search.value.focus({ preventScroll: true });
  search.value.select?.();
  return true;
}

function focusBeforeTree() {
  const pendingSelect = panelEl.value?.querySelector?.(".pending .wgui-select");
  if (pendingSelect) {
    pendingSelect.focus({ preventScroll: true });
    return;
  }
  focusSearch();
}

const nav = useRowNavigation({
  panelRoot: panelEl,
  container: list,
  rowSelector: "[data-node-id]",
  ids: visibleIds,
  idOf: (el) => Number(el.dataset.nodeId),
  selectedId: computed(() => state.value.selected),
  horizontalControls: false,
  onExitTop: focusBeforeTree,
  onPanelSearch: focusSearch,
  fallbackFocus: focusSearch,
  onRowKeydown: (event, { id, index, focusRow }) => {
    const row = visible.value[index];
    if (!row) return false;
    if (event.key === "ArrowRight") {
      event.preventDefault();
      event.stopPropagation();
      if (row.open) {
        const next = visible.value[index + 1];
        if (next) focusRow(next.node.id);
      } else if (row.expandable) toggle(row);
      return true;
    }
    if (event.key === "ArrowLeft") {
      event.preventDefault();
      event.stopPropagation();
      if (row.open && !needle.value) toggle(row);
      else if (row.node.depth) focusRow(row.node.parent);
      return true;
    }
    if (event.key === " ") {
      event.preventDefault();
      event.stopPropagation();
      if (row.expandable && !needle.value) toggle(row);
      return true;
    }
    if (event.key === "Enter") {
      event.preventDefault();
      event.stopPropagation();
      selectNode(id, { focusInspector: true });
      return true;
    }
    return false;
  },
});

function focusAfterSearch() {
  const pendingSelect = panelEl.value?.querySelector?.(".pending .wgui-select");
  if (pendingSelect) {
    pendingSelect.focus({ preventScroll: true });
    return;
  }
  if (visible.value.length) nav.focusRow(visible.value[0].node.id);
}

function onSearchKeydown(event) {
  if (event.altKey || event.ctrlKey || event.metaKey) return;
  if (event.key === "Escape") {
    event.preventDefault();
    event.stopPropagation();
    if (filter.value) filter.value = "";
    else nav.focusCurrent();
  } else if (event.key === "ArrowRight" && clearButton.value &&
             search.value.selectionStart === search.value.value.length &&
             search.value.selectionEnd === search.value.value.length) {
    event.preventDefault();
    event.stopPropagation();
    clearButton.value.focus({ preventScroll: true });
  } else if (event.key === "ArrowDown" || event.key === "Enter") {
    event.preventDefault();
    event.stopPropagation();
    focusAfterSearch();
  }
}

function onClearKeydown(event) {
  if (event.altKey || event.ctrlKey || event.metaKey) return;
  if (event.key === "ArrowLeft") {
    event.preventDefault();
    event.stopPropagation();
    focusSearch();
  } else if (event.key === "ArrowDown") {
    event.preventDefault();
    event.stopPropagation();
    focusAfterSearch();
  }
}

function onPendingKeydown(event) {
  if (event.altKey || event.ctrlKey || event.metaKey) return;
  if (event.key === "Escape" || event.key === "ArrowUp") {
    event.preventDefault();
    event.stopPropagation();
    focusSearch();
  } else if (event.key === "ArrowDown") {
    event.preventDefault();
    event.stopPropagation();
    if (visible.value.length) nav.focusRow(visible.value[0].node.id);
  }
}

function selectNode(id, { focusInspector = false } = {}) {
  inspectNode(id, undefined, list.value?.ownerDocument.defaultView, { focus: focusInspector });
  if (!focusInspector) nav.focusRow(id);
}

function toggle(row) {
  expanded.value.set(row.node.id, !row.open);
  nav.focusRow(row.node.id);
}

function choose(param, value) {
  client.request("set", { id: param, value }).then(
    () => (choiceError.value = null),
    (failure) => (choiceError.value = failure.message),
  );
}

function nodePathOf(id) {
  if (id === null || id === undefined) return "";
  const byId = new Map(state.value.nodes.map((node) => [node.id, node]));
  const parts = [];
  for (let node = byId.get(id); node && node.depth > 0; node = byId.get(node.parent)) {
    const label = node.type ? (node.name ? `${node.type}:${node.name}` : node.type) : node.name;
    parts.push(label);
  }
  return parts.length ? `/${parts.reverse().join("/")}` : "/";
}

useContextTarget(list, "node", ({ target }) => {
  const rowEl = target?.closest?.("[data-node-id]");
  if (!rowEl) return null;
  const nodeId = Number(rowEl.dataset.nodeId);
  const nodePath = nodePathOf(nodeId);
  const view = list.value?.ownerDocument?.defaultView ?? globalThis.window;
  return {
    nodeId,
    nodePath,
    commands: {
      copy_path: {
        hidden: !nodePath,
        run: () => void writeClipboardText(nodePath, view),
      },
    },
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
    <div v-if="state.pending.length" class="pending">
      <label v-for="choice in state.pending" :key="choice.param">
        <span>{{ t("pending.label", { name: choice.name }) }}</span>
        <Select :options="choice.options" :placeholder="t('pending.choose')"
          @update:model-value="choose(choice.param, $event)" @keydown="onPendingKeydown" />
      </label>
      <div v-if="choiceError" class="error">{{ choiceError }}</div>
    </div>
    <div ref="list" class="tree-list" role="tree" :aria-label="t('list.aria')" @pointerdown="nav.onPointerDown" @focusin="nav.onFocusIn" @keydown="nav.onKeydown">
      <div v-if="needle && !visible.length" class="wgui-panel-empty" role="status">{{ t("empty") }}</div>
      <div
        v-for="row in visible"
        :key="row.node.id"
        role="treeitem"
        class="tree-row wgui-row"
        :class="{ selected: state.selected === row.node.id, retiring: row.node.retiring }"
        :data-node-id="row.node.id"
        :tabindex="row.node.id === nav.tabStop.value ? 0 : -1"
        :aria-selected="state.selected === row.node.id"
        :aria-expanded="row.expandable ? row.open : undefined"
        :aria-level="row.node.depth + 1"
        :aria-posinset="row.position"
        :aria-setsize="row.count"
        :aria-label="row.label"
        :aria-description="row.node.status?.detail || row.node.status?.state"
        @click="selectNode(row.node.id)"
      >
        <span v-for="(continued, level) in row.guides" :key="level" class="tree-guide" :class="{ continued }" aria-hidden="true" />
        <span v-if="row.node.depth" class="tree-guide elbow" :class="{ last: row.last }" aria-hidden="true" />
        <span class="tree-content">
          <button
            v-if="row.expandable && !needle"
            type="button"
            class="twisty wgui-ghost-btn"
            :class="{ open: row.open }"
            tabindex="-1"
            :aria-label="row.open ? t('branch.collapse') : t('branch.expand')"
            @mousedown.prevent
            @click.stop="toggle(row)"
          >
            <ChevronRight :size="13" aria-hidden="true" />
          </button>
          <span v-else class="twisty" :class="{ open: row.open }" aria-hidden="true">
            <ChevronRight v-if="row.open" :size="13" />
          </span>
          <span class="tree-label" :title="`${row.label} #${row.node.id}`">
            <span class="type">{{ row.type }}</span><span v-if="row.name" class="name">{{ row.name }}</span><span v-if="row.implementation" class="implementation">{{ row.implementation }}</span>
          </span>
          <span v-if="row.node.status" class="dot" :class="row.node.status.state" :title="row.node.status.detail || row.node.status.state" />
        </span>
      </div>
    </div>
  </div>
</template>
