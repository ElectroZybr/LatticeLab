<script>
import { FolderTree } from "lucide-vue-next";

export const panel = { kind: "tree", title: "Дерево", icon: FolderTree };
</script>

<script setup>
import { computed, ref } from "vue";
import { client } from "../client.js";
import { useClient } from "../useClient.js";

const state = useClient();
const collapsed = ref(new Set());
const filter = ref("");
const choiceError = ref(null);

const parents = computed(() => new Set(state.value.nodes.map((node) => node.parent)));

// Nodes come in pre-order: a node's descendants are the following nodes that are deeper.
const visible = computed(() => {
  const nodes = state.value.nodes;
  if (filter.value) {
    const needle = filter.value.toLowerCase();
    return nodes.filter((node) => `${node.name} ${node.type} ${node.implementation}`.toLowerCase().includes(needle));
  }
  const result = [];
  let hiddenBelow = Infinity;
  for (const node of nodes) {
    if (node.depth > hiddenBelow) continue;
    hiddenBelow = collapsed.value.has(node.id) ? node.depth : Infinity;
    result.push(node);
  }
  return result;
});

function toggle(id) {
  const next = new Set(collapsed.value);
  if (!next.delete(id)) next.add(id);
  collapsed.value = next;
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
    <input v-model="filter" class="filter" placeholder="Поиск по имени и типу" />
    <div v-if="state.pending.length" class="pending">
      <label v-for="choice in state.pending" :key="choice.param">
        <span>Нужен выбор: {{ choice.name }}</span>
        <select @change="choose(choice.param, $event.target.value)">
          <option value="" selected disabled>выбрать…</option>
          <option v-for="option in choice.options" :key="option">{{ option }}</option>
        </select>
      </label>
      <div v-if="choiceError" class="error">{{ choiceError }}</div>
    </div>
    <div class="tree-list" role="tree">
      <div
        v-for="node in visible"
        :key="node.id"
        role="treeitem"
        class="tree-row"
        :class="{ selected: state.selected === node.id, retiring: node.retiring }"
        :aria-selected="state.selected === node.id"
        :style="{ paddingLeft: `${filter ? 8 : 8 + node.depth * 14}px` }"
        @click="client.select(node.id)"
      >
        <button
          class="twisty"
          :style="{ visibility: !filter && parents.has(node.id) ? 'visible' : 'hidden' }"
          aria-label="Свернуть или развернуть"
          @click.stop="toggle(node.id)"
        >
          {{ collapsed.has(node.id) ? "▸" : "▾" }}
        </button>
        <span v-if="node.status" class="dot" :class="node.status.state" :title="node.status.detail || node.status.state" />
        <span class="name">{{ node.name || "root" }}</span>
        <span class="type">{{ node.implementation || node.type }}</span>
      </div>
    </div>
  </div>
</template>
