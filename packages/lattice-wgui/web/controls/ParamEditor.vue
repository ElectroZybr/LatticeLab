<script setup>
import { computed } from "vue";
import { dragSensitivity, dragStep, hexColor, NumberDrag, NumberSlider, ValueInput } from "wgui";
import ColorInput from "./ColorInput.vue";
import { isNumeric, paramSliderStep, parseParamInput, vectorSize } from "./paramInput.js";

const props = defineProps({ type: String, rules: Object, value: null, settings: Object });
const emit = defineEmits(["commit", "invalid"]);

const size = computed(() => vectorSize(props.type));
const integer = computed(() => props.type === "int");
const percent = computed(() => isNumeric(props.type) ?
  paramSliderStep(props.rules, props.settings, integer.value) : 0);

function commitComponent(index, component) {
  const current = props.value ?? Array(size.value).fill(0);
  emit("commit", current.map((old, i) => (i === index ? component : old)));
}

function commitChoice(text) {
  emit("commit", isNumeric(props.type) ? Number(text) : text);
}
</script>

<template>
  <select v-if="rules.choices" :value="String(value ?? '')" @change="commitChoice($event.target.value)">
    <option v-for="choice in rules.choices" :key="String(choice)">{{ choice }}</option>
  </select>
  <input v-else-if="type === 'bool'" type="checkbox" :checked="!!value" @change="emit('commit', $event.target.checked)" />
  <ColorInput
    v-else-if="type === 'string' && hexColor(value)"
    :value="value"
    @commit="emit('commit', $event)"
    @invalid="emit('invalid', $event)"
  />
  <div v-else-if="size" class="vector">
    <ValueInput
      v-for="index in size"
      :key="index"
      type="float"
      :value="value?.[index - 1]"
      :width="64"
      :parse="parseParamInput"
      @commit="commitComponent(index - 1, $event)"
      @invalid="emit('invalid', $event)"
    />
  </div>
  <div v-else-if="percent" class="range">
    <NumberSlider
      :value="value"
      :min="rules.min"
      :max="rules.max"
      :step-percent="percent"
      :scale="settings?.scale"
      :integer="integer"
      @commit="emit('commit', $event)"
    />
    <ValueInput :type="type" :value="value" :width="68" :parse="parseParamInput"
      @commit="emit('commit', $event)" @invalid="emit('invalid', $event)" />
  </div>
  <NumberDrag
    v-else-if="isNumeric(type) && (rules.min == null || rules.max == null)"
    :value="value"
    :min="rules.min"
    :max="rules.max"
    :integer="integer"
    :step="dragStep(settings, integer)"
    :sensitivity="dragSensitivity(value, settings, integer)"
    :parse="parseParamInput"
    @commit="emit('commit', $event)"
    @invalid="emit('invalid', $event)"
  />
  <code v-else-if="type === 'array' || type === 'object'" class="readonly">{{ JSON.stringify(value) }}</code>
  <ValueInput v-else :type="type" :value="value" :parse="parseParamInput"
    @commit="emit('commit', $event)" @invalid="emit('invalid', $event)" />
</template>
