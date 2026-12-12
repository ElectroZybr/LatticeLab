<script setup lang="ts">
import { computed } from "vue";
import type { ExportId, LatticeValue, ParamRules } from "../../../packages/lattice-sdk/src/index.ts";
import NumberDrag from "../../controls/NumberDrag.vue";
import NumberSlider from "../../controls/NumberSlider.vue";
import Select from "../../controls/Select.vue";
import ValueInput from "../../controls/ValueInput.vue";
import { hexColor } from "../../controls/format.js";
import { dragSensitivity, dragStep } from "../../controls/numberScale.js";
import ColorInput from "./ColorInput.vue";
import { axes, isNumeric, isScalar, paramSliderStep, parseParamInput, vectorSize } from "./input.ts";
import type { NumericSettingsData, ParamErrorInfo } from "./types.ts";

const props = defineProps<{
  type?: string;
  rules: ParamRules;
  value?: LatticeValue;
  sliderValue?: LatticeValue;
  settings?: NumericSettingsData | null;
  commitOnRelease?: boolean;
  relativePointer?: boolean;
  linkTitle?: string;
  source?: ExportId;
  unavailable?: boolean;
}>();

const emit = defineEmits<{
  commit: [value: LatticeValue, initialSource?: ExportId | null];
  invalid: [error: ParamErrorInfo];
  "gesture-start": [];
  "gesture-end": [];
}>();

const size = computed(() => vectorSize(props.type));
const integer = computed(() => props.type === "int");
const numbers = computed<number[]>(() =>
  size.value
    ? (Array.isArray(props.value) ? (props.value as number[]) : Array<number>(size.value).fill(0))
    : [typeof props.value === "number" ? props.value : 0]);
const percent = computed(() => (isScalar(props.type) ? paramSliderStep(props.rules, props.settings, integer.value) : 0));
const sliderNumber = computed(() => {
  const candidate = props.sliderValue ?? props.value;
  return typeof candidate === "number" ? candidate : 0;
});

function commitComponent(index: number, component: number): void {
  emit("commit", size.value ? numbers.value.map((old, i) => (i === index ? component : old)) : component);
}

function commitChoice(choice: LatticeValue): void {
  const literal = typeof choice === "string" && choice.startsWith("&") ? `\\${choice}` : choice;
  emit("commit", literal);
}

function forward(value: LatticeValue, initialSource?: ExportId | null): void {
  emit("commit", value, initialSource);
}
</script>

<template>
  <ColorInput
    v-if="type === 'string' && typeof value === 'string' && hexColor(value) && (!rules.choices || unavailable)"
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
  <Select v-else-if="rules.choices" :title="linkTitle" :model-value="typeof value === 'string' || typeof value === 'number' ? value : ''" :options="rules.choices"
    @update:model-value="commitChoice" />
  <input v-else-if="type === 'bool'" type="checkbox" :title="linkTitle" :checked="Boolean(value)"
    @change="emit('commit', ($event.target as HTMLInputElement).checked)" />
  <div v-else-if="isNumeric(type)" class="number-fields" :class="{ vector: size, range: percent }">
    <NumberSlider
      v-if="percent > 0"
      :value="sliderNumber"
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
