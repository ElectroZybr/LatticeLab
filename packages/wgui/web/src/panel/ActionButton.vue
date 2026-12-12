<script setup lang="ts">
import { computed, ref, shallowRef, watch } from "vue";
import type { ExportDescriptor, LatticeValue } from "../../packages/lattice-sdk/src/index.ts";
import { client } from "../client.js";
import { useContextTarget, writeClipboardText } from "../controls/contextMenu.js";
import { parseInput } from "../controls/format.js";
import { useDescription } from "./exports.ts";
import { messageOf } from "./mirror.ts";
import { nodeIdOf, type NodeSource } from "./nodes.ts";

const props = defineProps<{
  node?: NodeSource;
  name?: string;
  entry?: ExportDescriptor;
  label?: string;
  tabStop?: boolean;
}>();

const rowEl = ref<HTMLElement | null>(null);
const texts = ref<string[]>([]);
const busy = ref(false);
const output = shallowRef<LatticeValue[] | null>(null);
const error = ref<string | null>(null);

const description = useDescription(() => (props.entry || !props.node ? null : nodeIdOf(props.node)));
const descriptor = computed<ExportDescriptor | undefined>(() =>
  props.entry ?? description.value?.exports.find((item) => item.kind === "action" && item.name === props.name));
const argsList = computed(() => descriptor.value?.arguments ?? descriptor.value?.args ?? []);
const buttonLabel = computed(() => props.label ?? descriptor.value?.name ?? props.name ?? "");

watch(
  () => [descriptor.value?.id, argsList.value.length] as const,
  ([, length]) => {
    texts.value = Array.from({ length }, () => "");
    output.value = null;
    error.value = null;
  },
  { immediate: true },
);

useContextTarget(rowEl, "action", () => {
  const current = descriptor.value;
  if (!current) return null;
  return {
    exportPath: current.path ?? "",
    exportId: current.id,
    exportName: current.name,
    commands: {
      copy_path: {
        hidden: !current.path,
        run: () => void writeClipboardText(current.path ?? "", rowEl.value?.ownerDocument.defaultView ?? globalThis.window),
      },
    },
  };
});

async function run(): Promise<void> {
  const current = descriptor.value;
  if (!current) return;
  busy.value = true;
  output.value = error.value = null;
  try {
    const filled = argsList.value.map((argument, i) => ({ text: texts.value[i] ?? "", type: argument.type }));
    while (filled.length && filled.at(-1)!.text === "") filled.pop();
    const args = filled.map(({ text, type }) =>
      type === "bool" ? text === "true" : (parseInput(text, type) as LatticeValue));
    output.value = await client.sdk.invoke(current.id, args);
  } catch (failure) {
    error.value = messageOf(failure);
  } finally {
    busy.value = false;
  }
}

function onRowKeydown(event: KeyboardEvent): void {
  if (event.altKey || event.ctrlKey || event.metaKey) return;
  const row = event.currentTarget as HTMLElement | null;
  if (!row || event.target !== row || (event.key !== "Enter" && event.key !== " ")) return;
  event.preventDefault();
  if (argsList.value.length) {
    const input = row.querySelector<HTMLElement>(".arguments input");
    input?.focus({ preventScroll: true });
  } else {
    void run();
  }
}
</script>

<template>
  <div ref="rowEl" class="row action wgui-field wgui-row" :data-export-id="descriptor?.id" :tabindex="tabStop ? 0 : -1"
    @keydown="onRowKeydown">
    <button data-focus-slot="action" :title="buttonLabel" :disabled="busy || !descriptor" @click="run">{{ buttonLabel }}</button>
    <div class="arguments">
      <input v-for="(argument, index) in argsList" :key="argument.name" v-model="texts[index]"
        :class="{ numeric: argument.type === 'int' || argument.type === 'float' }"
        :placeholder="argument.name" :aria-label="argument.name" />
    </div>
    <div v-if="error" class="error">{{ error }}</div>
    <code v-if="output?.length" class="readonly">{{ JSON.stringify(output) }}</code>
  </div>
</template>
