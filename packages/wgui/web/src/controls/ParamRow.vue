<script setup>
import { onUnmounted, ref } from "vue";
import { client } from "../client.js";
import ParamEditor from "./ParamEditor.vue";

const props = defineProps({ entry: Object });
const value = ref(props.entry.value);
const error = ref(null);
onUnmounted(client.watch(props.entry.id, (next) => (value.value = next)));

async function commit(next) {
  try {
    await client.request("set", { id: props.entry.id, value: next });
    error.value = null;
  } catch (failure) {
    error.value = failure;
  }
}
</script>

<template>
  <div class="row" :class="{ invalid: error }">
    <label :title="`#${entry.id} · ${entry.type}`">{{ entry.name }}</label>
    <ParamEditor :type="entry.type" :rules="entry.rules" :value="value" @commit="commit" @invalid="error = $event" />
    <div v-if="error" class="error">
      {{ error.message }}<template v-if="error.expected?.length"> · ожидается: {{ error.expected.join(", ") }}</template>
    </div>
  </div>
</template>
