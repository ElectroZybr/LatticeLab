<script setup>
import { computed, inject, ref, watch } from "vue";
import ColorInput from "./ColorInput.vue";
import NumberDrag from "./NumberDrag.vue";
import ValueInput from "./ValueInput.vue";
import { hexColor, isNumeric, vectorSize } from "./format.js";
import { editorSettings } from "./editors.js";
import { numberScale, sliderStep } from "./numberScale.js";

const props = defineProps({ type: String, rules: Object, value: null });
const emit = defineEmits(["commit", "invalid"]);

const size = computed(() => vectorSize(props.type));
const settings = inject(editorSettings, null);
const axis = computed(() => {
  if (!isNumeric(props.type)) return null;
  const { min, max } = props.rules;
  const integer = props.type === "int";
  const profile = settings?.value;
  return numberScale(min, max, sliderStep(min, max, profile, integer), profile?.scale, integer);
});

const slider = ref(null);
let sliding = false;
// The native thumb follows input while dragging, even if the runtime is still reporting an older value.
watch([slider, () => props.value, axis], ([input, value, range]) => {
  if (input && range && !sliding) input.value = range.position(value);
}, { flush: "post" });

function slide(event) {
  sliding = true;
  emit("commit", axis.value.value(event.currentTarget.valueAsNumber));
}

function finishSlide() {
  sliding = false;
}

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
      @commit="commitComponent(index - 1, $event)"
      @invalid="emit('invalid', $event)"
    />
  </div>
  <div v-else-if="axis" class="range">
    <input
      ref="slider"
      type="range"
      :aria-valuetext="String(value ?? '')"
      min="0"
      :max="axis.last"
      step="1"
      @input="slide"
      @change="finishSlide"
      @pointercancel="finishSlide"
      @blur="finishSlide"
    />
    <ValueInput :type="type" :value="value" :width="68" @commit="emit('commit', $event)" @invalid="emit('invalid', $event)" />
  </div>
  <NumberDrag
    v-else-if="isNumeric(type) && (rules.min == null || rules.max == null)"
    :type="type"
    :rules="rules"
    :settings="settings"
    :value="value"
    @commit="emit('commit', $event)"
    @invalid="emit('invalid', $event)"
  />
  <code v-else-if="type === 'array' || type === 'object'" class="readonly">{{ JSON.stringify(value) }}</code>
  <ValueInput v-else :type="type" :value="value" @commit="emit('commit', $event)" @invalid="emit('invalid', $event)" />
</template>
