<script setup>
import { onUnmounted, ref } from "vue";
import { client } from "../client.js";
import ParamEditor from "./ParamEditor.vue";
import ValueInput from "./ValueInput.vue";
import { formatValue } from "./format.js";

const props = defineProps({ entry: Object });
const value = ref(props.entry.value);
const link = ref(props.entry.link ?? null); // the export it follows: `&bg`
const error = ref(null);
onUnmounted(
  client.watch(props.entry.id, (next, followed) => {
    value.value = next;
    if (followed !== undefined) link.value = followed;
  }),
);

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
    <!-- A param following another export shows the link itself; its value is in the hint. A value of its own ends the link. -->
    <ValueInput
      v-if="link"
      class="linked"
      :class="{ broken: link.broken }"
      :type="entry.type"
      :value="value"
      :text="`&${link.name}`"
      :title="`${link.broken ? 'ссылка оборвана, последнее значение' : 'значение'}: ${formatValue(value, entry.type)}; своё значение снимает ссылку`"
      @commit="commit"
      @invalid="error = $event"
    />
    <ParamEditor v-else :type="entry.type" :rules="entry.rules" :value="value" @commit="commit" @invalid="error = $event" />
    <div v-if="error" class="error">
      {{ error.message }}<template v-if="error.expected?.length"> · ожидается: {{ error.expected.join(", ") }}</template>
    </div>
  </div>
</template>
