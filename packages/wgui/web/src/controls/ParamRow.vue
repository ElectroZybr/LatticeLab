<script setup>
import { SlidersHorizontal } from "lucide-vue-next";
import { computed, onUnmounted, provide, ref, watch } from "vue";
import { client } from "../client.js";
import ColorInput from "./ColorInput.vue";
import NumericSettings from "./NumericSettings.vue";
import ParamEditor from "./ParamEditor.vue";
import ValueInput from "./ValueInput.vue";
import { formatValue, hexColor, isNumeric } from "./format.js";
import { editorSettings, useNumericEditor } from "./editors.js";
import { overrides, revert, revertRange } from "../config.js";

const props = defineProps({ entry: Object });
const value = ref(props.entry.value);
const link = ref(props.entry.link ?? null); // the export it follows: `&bg`
const error = ref(null);
const appliedRange = ref(null);
const rules = computed(() => appliedRange.value
  ? { ...props.entry.rules, min: appliedRange.value[0], max: appliedRange.value[1] }
  : props.entry.rules);
watch(() => props.entry.rules, () => { appliedRange.value = null; });
const canEditNumber = () => isNumeric(props.entry.type) && !props.entry.rules.choices;
const editor = useNumericEditor(() => props.entry.id, canEditNumber);
const numericSettings = computed(() => ({
  ...editor.settings.value,
  configuredStep: editor.entries.value.step?.value,
}));
provide(editorSettings, numericSettings);
const configuring = ref(false);
const settingsButton = ref(null);
const editedSettings = computed(() => Object.values(editor.entries.value).filter(({ id }) => overrides.params.has(id)));
const editedRange = computed(() => overrides.ranges.has(props.entry.id));
watch(editor.available, (available) => { if (!available) configuring.value = false; });

async function setRange(range) {
  const current = value.value;
  const next = Math.max(range[0], Math.min(range[1], current));
  const clamp = Number.isFinite(current) && next !== current;
  if (clamp && link.value) throw { message: "Значение связанного параметра выходит за новые границы" };
  await client.request("set", { id: props.entry.id, value: { range, ...(clamp ? { value: next } : {}) } });
  appliedRange.value = range;
  if (clamp && value.value === current) value.value = next;
  await editor.refresh();
}

async function revertEditor() {
  if (editedRange.value) await revertRange(props.entry.id);
  for (const { id } of editedSettings.value) await revert(id);
  await editor.refresh(true);
}

function closeSettings(reason) {
  configuring.value = false;
  if (reason !== "outside") settingsButton.value?.focus({ preventScroll: true });
}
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
        :title="configured ? `Вернуть значение из конфига: ${configuredText}` : ''"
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
      <ParamEditor v-else :type="entry.type" :rules="rules" :value="value" @commit="commit" @invalid="error = $event" />
      <button
        v-if="editor.available.value"
        ref="settingsButton"
        type="button"
        class="number-settings"
        title="Настройки числового редактора"
        aria-label="Настройки числового редактора"
        aria-haspopup="dialog"
        :aria-expanded="configuring"
        @click="configuring = !configuring"
      ><SlidersHorizontal :size="14" aria-hidden="true" /></button>
    </div>
    <NumericSettings
      v-if="configuring && settingsButton"
      :anchor="settingsButton"
      :title="`settings:${entry.name}`"
      :type="entry.type"
      :rules="rules"
      :value="value"
      :settings="numericSettings"
      :fields="editor.entries.value"
      :save="editor.save"
      :set-range="setRange"
      :revert="editedRange || editedSettings.length ? revertEditor : undefined"
      @dismiss="closeSettings"
    />
    <div v-if="error" class="error">
      {{ error.message }}<template v-if="error.expected?.length"> · ожидается: {{ error.expected.join(", ") }}</template>
    </div>
  </div>
</template>
