<script setup>
import { computed } from "vue";
import { dragSensitivity, dragStep, hexColor, NumberDrag, NumberSlider, Select, ValueInput } from "wgui";
import ColorInput from "./ColorInput.vue";
import { axes, isNumeric, isScalar, paramSliderStep, parseParamInput, vectorSize } from "./paramInput.js";

const props = defineProps({
  type: String, rules: Object, value: null, sliderValue: null, settings: Object, commitOnRelease: Boolean,
  relativePointer: Boolean, linkTitle: String, source: Number, unavailable: Boolean,
});
const emit = defineEmits(["commit", "invalid", "gesture-start", "gesture-end"]);

const size = computed(() => vectorSize(props.type));
const integer = computed(() => props.type === "int");
const numbers = computed(() => size.value ? (props.value ?? Array(size.value).fill(0)) : [props.value]);
const percent = computed(() => isScalar(props.type) ?
  paramSliderStep(props.rules, props.settings, integer.value) : 0);

function commitComponent(index, component) {
  emit("commit", size.value ? numbers.value.map((old, i) => (i === index ? component : old)) : component);
}

function commitChoice(choice) {
  const literal = typeof choice === "string" && choice.startsWith("&") ? `\\${choice}` : choice;
  emit("commit", literal);
}

const forward = (...args) => emit("commit", ...args);
</script>

<template>
  <ColorInput
    v-if="type === 'string' && hexColor(value) && (!rules.choices || unavailable)"
    :value="value"
    :title="linkTitle"
    :source="source"
    :unavailable="unavailable"
    @commit="forward"
    @invalid="emit('invalid', $event)"
    @gesture-start="emit('gesture-start')"
    @gesture-end="emit('gesture-end')"
  />
  <ValueInput v-else-if="unavailable" :title="linkTitle" :type="type" :value="value" :parse="parseParamInput"
    @commit="forward" @invalid="emit('invalid', $event)" />
  <Select v-else-if="rules.choices" :title="linkTitle" :model-value="value" :options="rules.choices"
    @update:model-value="commitChoice" />
  <input v-else-if="type === 'bool'" type="checkbox" :title="linkTitle" :checked="!!value" @change="emit('commit', $event.target.checked)" />
  <div v-else-if="isNumeric(type)" class="number-fields" :class="{ vector: size, range: percent }">
    <NumberSlider
      v-if="percent > 0"
      :value="sliderValue ?? value"
      :min="rules.min"
      :max="rules.max"
      :step-percent="percent"
      :scale="settings?.scale"
      :integer="integer"
      :commit-on-release="commitOnRelease"
      :title="linkTitle"
      @commit="emit('commit', $event)"
      @gesture-start="emit('gesture-start')"
      @gesture-end="emit('gesture-end')"
    />
    <NumberDrag
      v-for="(number, index) in numbers"
      :key="index"
      :data-wgui-axis="size ? axes[index] : undefined"
      :value="number"
      :label="size ? axes[index] : undefined"
      v-bind="linkTitle ? { title: linkTitle } : {}"
      :min="rules.min"
      :max="rules.max"
      :integer="integer"
      :step="dragStep(settings, integer)"
      :sensitivity="dragSensitivity(number, settings, integer)"
      :parse="size ? undefined : parseParamInput"
      :commit-on-release="commitOnRelease"
      :relative-pointer="relativePointer"
      @commit="commitComponent(index, $event)"
      @invalid="emit('invalid', $event)"
      @gesture-start="emit('gesture-start')"
      @gesture-end="emit('gesture-end')"
    />
  </div>
  <code v-else-if="type === 'array' || type === 'object'" class="readonly" :title="linkTitle">{{ JSON.stringify(value) }}</code>
  <ValueInput v-else :title="linkTitle" :type="type" :value="value" :parse="parseParamInput"
    @commit="forward" @invalid="emit('invalid', $event)" />
</template>
