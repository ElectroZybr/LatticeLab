<script setup>
import { ref } from "vue";
import { client, parseInput, useContextTarget, writeClipboardText } from "wgui";

const props = defineProps({ entry: Object, tabStop: Boolean });
const rowEl = ref(null);
const texts = ref(props.entry.arguments.map(() => ""));
const busy = ref(false);
const output = ref(null);
const error = ref(null);

useContextTarget(rowEl, "action", () => ({
  exportPath: props.entry.path ?? "",
  exportId: props.entry.id,
  exportName: props.entry.name,
  commands: {
    copy_path: {
      hidden: !props.entry.path,
      run: () => void writeClipboardText(props.entry.path, rowEl.value?.ownerDocument?.defaultView ?? globalThis.window),
    },
  },
}));

async function run() {
  busy.value = true;
  output.value = error.value = null;
  try {
    const filled = props.entry.arguments.map((argument, i) => ({ text: texts.value[i], type: argument.type }));
    while (filled.length && filled.at(-1).text === "") filled.pop();
    const args = filled.map(({ text, type }) => (type === "bool" ? text === "true" : parseInput(text, type)));
    output.value = await client.request("invoke", { id: props.entry.id, args });
  } catch (failure) {
    error.value = failure.message;
  } finally {
    busy.value = false;
  }
}
function onRowKeydown(event) {
  if (event.altKey || event.ctrlKey || event.metaKey) return;
  const row = event.currentTarget;
  if (event.target === row && (event.key === "Enter" || event.key === " ")) {
    event.preventDefault();
    if (props.entry.arguments.length) {
      const input = row.querySelector(".arguments input");
      input?.focus({ preventScroll: true });
    } else {
      run();
    }
  }
}
</script>

<template>
  <div ref="rowEl" class="row action wgui-field wgui-row" :data-export-id="entry.id" :tabindex="tabStop ? 0 : -1"
    @keydown="onRowKeydown">
    <button data-focus-slot="action" :title="entry.name" :disabled="busy" @click="run">{{ entry.name }}</button>
    <div class="arguments">
      <input v-for="(argument, index) in entry.arguments" :key="argument.name" v-model="texts[index]"
        :class="{ numeric: argument.type === 'int' || argument.type === 'float' }"
        :placeholder="argument.name" :aria-label="argument.name" />
    </div>
    <div v-if="error" class="error">{{ error }}</div>
    <code v-if="output?.length" class="readonly">{{ JSON.stringify(output) }}</code>
  </div>
</template>
