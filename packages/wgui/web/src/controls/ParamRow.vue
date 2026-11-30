<script setup>
import { computed, onUnmounted, ref } from "vue";
import { client } from "../client.js";
import ColorInput from "./ColorInput.vue";
import ParamEditor from "./ParamEditor.vue";
import ValueInput from "./ValueInput.vue";
import { formatValue, hexColor } from "./format.js";
import { overrides, revert } from "../config.js";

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

// The user's value differs from what the configuration gives: ↺ goes back to it.
const configured = computed(() =>
  overrides.params.has(props.entry.id) ? { value: overrides.params.get(props.entry.id) } : null,
);
const configuredText = computed(() => {
  const value = configured.value?.value;
  return typeof value === "string" && value.startsWith("&") ? value : formatValue(value, props.entry.type);
});

async function back() {
  try {
    await revert(props.entry.id);
    error.value = null;
  } catch (failure) {
    error.value = failure;
  }
}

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
    <div class="value">
      <button
        v-if="overrides.available"
        class="revert"
        :class="{ hidden: !configured }"
        :disabled="!configured"
        :title="configured ? `Вернуть к конфигу: ${configuredText}` : ''"
        @click="back"
      >
        ↺
      </button>
      <ColorInput
        v-if="entry.type === 'string' && hexColor(value) && (link || !entry.rules.choices)"
        :value="value"
        :link="link"
        :defer="Boolean(entry.rules.choices)"
        @commit="commit"
        @invalid="error = $event"
      />
      <div v-else-if="link" class="color">
        <ValueInput
          class="linked"
          :class="{ broken: link.broken }"
          :type="entry.type"
          :value="value"
          :text="`&${link.name}`"
          :title="`${link.broken ? 'ссылка оборвана, последнее значение' : 'значение'}: ${formatValue(value, entry.type)}; своё значение снимает ссылку`"
          @commit="commit"
          @invalid="error = $event"
        />
      </div>
      <ParamEditor v-else :type="entry.type" :rules="entry.rules" :value="value" @commit="commit" @invalid="error = $event" />
    </div>
    <div v-if="error" class="error">
      {{ error.message }}<template v-if="error.expected?.length"> · ожидается: {{ error.expected.join(", ") }}</template>
    </div>
  </div>
</template>
