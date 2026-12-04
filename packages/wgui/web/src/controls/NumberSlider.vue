<script setup>
import { computed, onBeforeUnmount, ref, shallowRef, watch } from "vue";
import { numberScale } from "./numberScale.js";

const props = defineProps({ value: Number, min: Number, max: Number, stepPercent: Number, scale: String, integer: Boolean, commitOnRelease: Boolean });
const emit = defineEmits(["commit", "gesture-start", "gesture-end"]);
const axis = computed(() => numberScale(props.min, props.max, props.stepPercent, props.scale, props.integer));
const slider = ref(null);
const pointer = shallowRef(null);
const track = computed(() => pointer.value?.axis ?? axis.value);
let keyboardEditing = false;

// The thumb follows local input during the gesture, even if the panel reports an older value.
watch([slider, () => props.value, axis, pointer], ([input, value, range, gesture]) => {
  if (input && range && !gesture && !keyboardEditing) input.value = range.position(value);
}, { flush: "post" });

function start(event) {
  if (event.button !== 0 || pointer.value || !axis.value) return;
  const input = event.currentTarget;
  const { left, width } = input.getBoundingClientRect();
  const style = input.ownerDocument.defaultView.getComputedStyle(input);
  const thumb = Math.min(width, parseFloat(style.getPropertyValue("--range-thumb-width")) || 0);
  event.preventDefault();
  input.focus({ preventScroll: true });
  input.setPointerCapture(event.pointerId);
  const initial = input.valueAsNumber;
  pointer.value = { id: event.pointerId, left: left + thumb / 2, width: Math.max(1, width - thumb),
    axis: axis.value, initial, position: initial, deferred: props.commitOnRelease };
  emit("gesture-start");
  move(event);
}

function move(event) {
  const gesture = pointer.value;
  if (!gesture || gesture.id !== event.pointerId) return;
  const fraction = Math.max(0, Math.min(1, (event.clientX - gesture.left) / gesture.width));
  const position = Math.round(fraction * gesture.axis.last);
  if (position === gesture.position) return;
  gesture.position = position;
  event.currentTarget.value = position;
  if (!gesture.deferred) emit("commit", gesture.axis.value(position));
}

function finishPointer(event) {
  const gesture = pointer.value;
  if (!gesture || gesture.id !== event.pointerId) return;
  if (event.type === "pointerup") {
    move(event);
    if (gesture.deferred && gesture.position !== gesture.initial) emit("commit", gesture.axis.value(gesture.position));
  }
  pointer.value = null;
  emit("gesture-end");
}

function slide(event) {
  if (pointer.value || !axis.value) return;
  if (!keyboardEditing) {
    keyboardEditing = true;
    emit("gesture-start");
  }
  if (!props.commitOnRelease) emit("commit", axis.value.value(event.currentTarget.valueAsNumber));
}

function finishSlide(event) {
  if (!keyboardEditing) return;
  if (props.commitOnRelease && axis.value) {
    if (event.type === "change") emit("commit", axis.value.value(event.currentTarget.valueAsNumber));
    else event.currentTarget.value = axis.value.position(props.value);
  }
  keyboardEditing = false;
  emit("gesture-end");
}

onBeforeUnmount(() => {
  if (pointer.value || keyboardEditing) {
    pointer.value = null;
    keyboardEditing = false;
    emit("gesture-end");
  }
});
</script>

<template>
  <input
    v-if="track"
    ref="slider"
    class="number-slider"
    type="range"
    :aria-valuetext="String(value ?? '')"
    min="0"
    :max="track.last"
    step="1"
    @input="slide"
    @change="finishSlide"
    @pointerdown="start" @pointermove="move" @pointerup="finishPointer"
    @pointercancel="finishPointer" @lostpointercapture="finishPointer"
    @blur="finishSlide"
  />
</template>
