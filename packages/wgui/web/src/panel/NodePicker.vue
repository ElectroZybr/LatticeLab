<script setup lang="ts">
import { computed } from "vue";
import type { NodeId, TreeNode } from "../../packages/lattice-sdk/src/index.ts";
import { client } from "../client.js";
import Select from "../controls/Select.vue";
import { nodeIdOf, useNodes, type NodeFilter, type NodeSource } from "./nodes.ts";

const props = defineProps<{
  modelValue: NodeId | null;
  filter?: NodeFilter;
  parent?: NodeSource;
  placeholder?: string;
  disabled?: boolean;
  title?: string;
  ariaLabel?: string;
  label?: (node: TreeNode) => string;
}>();

const emit = defineEmits<{
  "update:modelValue": [value: NodeId | null];
  change: [value: NodeId | null];
}>();

const nodes = useNodes(() => props.filter ?? {});
const matching = computed(() => {
  if (props.parent === undefined) return nodes.value;
  const parentId = nodeIdOf(props.parent);
  return parentId === null ? [] : nodes.value.filter((node) => node.parent === parentId);
});

const options = computed(() =>
  matching.value.map((node) => ({
    value: node.id,
    label: props.label ? props.label(node) : (node.name || client.sdk.pathOf(node.id)),
  })));

function onSelect(value: string | number): void {
  const next = typeof value === "number" ? value : null;
  emit("update:modelValue", next);
  emit("change", next);
}
</script>

<template>
  <Select
    :model-value="modelValue ?? ''"
    :options="options"
    :placeholder="placeholder"
    :disabled="disabled || !options.length"
    :title="title"
    :aria-label="ariaLabel"
    @update:model-value="onSelect"
  />
</template>
