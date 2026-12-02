<script setup>
import { MoveHorizontal } from "lucide-vue-next";
import { onBeforeUnmount, ref } from "vue";
import ValueInput from "./ValueInput.vue";
import { roundGesture } from "./format.js";

const props = defineProps({
  value: Number, min: Number, max: Number, integer: Boolean, step: { type: Number, default: 0 },
  sensitivity: { type: Number, required: true }, parse: Function,
});
const emit = defineEmits(["commit", "invalid"]);
const preview = ref(null);
let drag = null;
let frame = null;

function start(event) {
  if (event.button !== 0 || drag || !Number.isFinite(props.value)) return;
  event.currentTarget.setPointerCapture(event.pointerId);
  const value = props.value;
  const { integer } = props;
  drag = {
    id: event.pointerId,
    x: event.clientX,
    value,
    sent: value,
    units: props.sensitivity,
    step: props.step,
    min: props.min ?? (integer ? Number.MIN_SAFE_INTEGER : -Number.MAX_VALUE),
    max: props.max ?? (integer ? Number.MAX_SAFE_INTEGER : Number.MAX_VALUE),
    integer,
    view: event.currentTarget.ownerDocument.defaultView,
  };
  preview.value = value;
}

function publish() {
  frame = null;
  if (preview.value === drag.sent) return;
  drag.sent = preview.value;
  emit("commit", drag.sent);
}

function move(event) {
  if (event.pointerId !== drag?.id || event.clientX === drag.x) return;
  const speed = event.altKey ? 0.1 : event.shiftKey ? 10 : 1;
  const units = drag.units * speed;
  const next = drag.value + (event.clientX - drag.x) * units;
  drag.x = event.clientX;
  drag.value = Math.max(drag.min, Math.min(drag.max, next));
  const index = drag.step ? drag.value / drag.step : 0;
  const snapped = drag.step && Number.isFinite(index) ? Math.round(index) * drag.step : drag.value;
  const value = drag.integer ? Math.round(snapped) : roundGesture(snapped, drag.step || units);
  preview.value = Math.max(drag.min, Math.min(drag.max, value));
  if (frame === null) frame = drag.view.requestAnimationFrame(publish);
}

function finish(event) {
  if (event.pointerId !== drag?.id) return;
  if (event.type === "pointerup") move(event);
  if (frame !== null) drag.view.cancelAnimationFrame(frame);
  publish();
  drag = null;
  preview.value = null;
}

onBeforeUnmount(() => {
  if (frame !== null) drag.view.cancelAnimationFrame(frame);
});
</script>

<template>
  <div class="number-drag" :class="{ dragging: preview !== null }">
    <span
      class="number-drag-handle"
      title="Потяните для изменения. Alt — точнее, Shift — быстрее"
      aria-hidden="true"
      @pointerdown="start"
      @pointermove="move"
      @pointerup="finish"
      @pointercancel="finish"
      @lostpointercapture="finish"
    ><MoveHorizontal :size="16" /></span>
    <ValueInput
      :type="integer ? 'int' : 'float'"
      :value="preview ?? value"
      :parse="parse"
      @commit="emit('commit', $event)"
      @invalid="emit('invalid', $event)"
    />
  </div>
</template>
