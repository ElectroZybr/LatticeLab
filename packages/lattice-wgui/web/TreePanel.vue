<script>
import { ChevronRight, FolderTree, Search, X } from "lucide-vue-next";

export const panel = { kind: "tree", group: "navigation", title: "Tree", icon: FolderTree };
</script>

<script setup>
import { computed, ref } from "vue";
import { client, revealPanel, useClient, useLocale } from "wgui";

const state = useClient();
const { t } = useLocale("lattice-wgui", "tree");
const expanded = ref(new Map());
const filter = ref("");
const choiceError = ref(null);
const list = ref(null);
const search = ref(null);
const focused = ref(null);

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
const tabStop = computed(() => {
  const rows = visible.value;
  return (rows.find(({ node }) => node.id === focused.value)
    ?? rows.find(({ node }) => node.id === state.value.selected)
    ?? rows[0])?.node.id;
});

function clearSearch() {
  filter.value = "";
  search.value?.focus();
}

function focusNode(id) {
  focused.value = id;
  list.value?.querySelector(`[data-node-id="${id}"]`)?.focus();
}

function selectNode(id) {
  client.select(id);
  revealPanel("inspector");
  focusNode(id);
}

function toggle(row) {
  expanded.value.set(row.node.id, !row.open);
  focusNode(row.node.id);
}

function navigate(event, row, index) {
  if (event.altKey || event.ctrlKey || event.metaKey) return;
  const rows = visible.value;
  let target;
  switch (event.key) {
    case "ArrowUp": target = rows[index - 1]; break;
    case "ArrowDown": target = rows[index + 1]; break;
    case "Home": target = rows[0]; break;
    case "End": target = rows.at(-1); break;
    case "ArrowRight":
      if (row.open) target = rows[index + 1];
      else if (row.expandable) toggle(row);
      break;
    case "ArrowLeft":
      if (row.open && !needle.value) toggle(row);
      else if (row.node.depth) focusNode(row.node.parent);
      break;
    case " ":
    case "Enter": selectNode(row.node.id); break;
    default: return;
  }
  event.preventDefault();
  event.stopPropagation();
  if (target) focusNode(target.node.id);
}

function choose(param, value) {
  client.request("set", { id: param, value }).then(
    () => (choiceError.value = null),
    (failure) => (choiceError.value = failure.message),
  );
}
</script>

<template>
  <div class="tree-panel">
    <div class="tree-search">
      <Search :size="14" aria-hidden="true" />
      <input ref="search" v-model="filter" class="filter" :aria-label="t('search.aria', null, 'Search tree')" :placeholder="t('search.placeholder', null, 'Name, type, or #ID')" @keydown.esc="clearSearch" />
      <button v-if="filter" type="button" :title="t('search.clear', null, 'Clear search')" :aria-label="t('search.clear', null, 'Clear search')" @click="clearSearch">
        <X :size="14" aria-hidden="true" />
      </button>
    </div>
    <div v-if="state.pending.length" class="pending">
      <label v-for="choice in state.pending" :key="choice.param">
        <span>{{ t("pending.label", { name: choice.name }, "Choice required: {name}") }}</span>
        <select @change="choose(choice.param, $event.target.value)">
          <option value="" selected disabled>{{ t("pending.choose", null, "choose…") }}</option>
          <option v-for="option in choice.options" :key="option">{{ option }}</option>
        </select>
      </label>
      <div v-if="choiceError" class="error">{{ choiceError }}</div>
    </div>
    <div v-if="needle && !visible.length" class="tree-empty" role="status">{{ t("empty", null, "Nothing found") }}</div>
    <div ref="list" class="tree-list" role="tree" :aria-label="t('list.aria', null, 'Lattice nodes')">
      <div
        v-for="(row, index) in visible"
        :key="row.node.id"
        role="treeitem"
        class="tree-row"
        :class="{ selected: state.selected === row.node.id, retiring: row.node.retiring }"
        :data-node-id="row.node.id"
        :tabindex="row.node.id === tabStop ? 0 : -1"
        :aria-selected="state.selected === row.node.id"
        :aria-expanded="row.expandable ? row.open : undefined"
        :aria-level="row.node.depth + 1"
        :aria-posinset="row.position"
        :aria-setsize="row.count"
        :aria-label="row.label"
        :aria-description="row.node.status?.detail || row.node.status?.state"
        @focus="focused = row.node.id"
        @click="selectNode(row.node.id)"
        @keydown="navigate($event, row, index)"
      >
        <span v-for="(continued, level) in row.guides" :key="level" class="tree-guide" :class="{ continued }" aria-hidden="true" />
        <span v-if="row.node.depth" class="tree-guide elbow" :class="{ last: row.last }" aria-hidden="true" />
        <span class="tree-content">
          <button
            v-if="row.expandable && !needle"
            type="button"
            class="twisty"
            :class="{ open: row.open }"
            tabindex="-1"
            :aria-label="row.open ? t('branch.collapse', null, 'Collapse branch') : t('branch.expand', null, 'Expand branch')"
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
