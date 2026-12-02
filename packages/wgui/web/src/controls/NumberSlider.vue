<script setup>
import { computed, ref, watch } from "vue";
import { numberScale } from "./numberScale.js";

const props = defineProps({ value: Number, min: Number, max: Number, stepPercent: Number, scale: String, integer: Boolean });
const emit = defineEmits(["commit"]);
const axis = computed(() => numberScale(props.min, props.max, props.stepPercent, props.scale, props.integer));
const slider = ref(null);
let sliding = false;

// The thumb follows local input during the gesture, even if the panel reports an older value.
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
</script>

<template>
  <input
    v-if="axis"
    ref="slider"
    class="number-slider"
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
</template>
