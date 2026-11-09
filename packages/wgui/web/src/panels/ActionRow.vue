<script setup>
import { ref } from "vue";
import { client } from "../client.js";
import { parseInput } from "./format.js";

const props = defineProps({ entry: Object });
const texts = ref(props.entry.arguments.map(() => ""));
const busy = ref(false);
const output = ref(null);
const error = ref(null);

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
</script>

<template>
  <div class="row action">
    <button :disabled="busy" @click="run">{{ entry.name }}</button>
    <div class="arguments">
      <input v-for="(argument, index) in entry.arguments" :key="argument.name" v-model="texts[index]" :placeholder="argument.name" />
    </div>
    <div v-if="error" class="error">{{ error }}</div>
    <code v-if="output?.length" class="readonly">{{ JSON.stringify(output) }}</code>
  </div>
</template>
