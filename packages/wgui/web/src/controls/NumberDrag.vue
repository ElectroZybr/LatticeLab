<script setup>
import { onBeforeUnmount, ref } from "vue";
import ValueInput from "./ValueInput.vue";
import { roundGesture } from "./format.js";
import { useLocale } from "../locale.js";

const { t } = useLocale("wgui", "controls");

const props = defineProps({
  value: Number, min: Number, max: Number, integer: Boolean, step: { type: Number, default: 0 },
  sensitivity: { type: Number, required: true }, label: String, parse: Function, commitOnRelease: Boolean,
  relativePointer: Boolean,
});
const emit = defineEmits(["commit", "invalid", "gesture-start", "gesture-end"]);
const preview = ref(null);
let drag = null;
let frame = null;
const DragThreshold = 3;

function start(event) {
  if (event.button !== 0 || drag || !Number.isFinite(props.value)) return;
  const target = event.target;
  const input = target.tagName === "INPUT";
  if (input && target.ownerDocument.activeElement === target) return;
  target.setPointerCapture(event.pointerId);
  const value = props.value;
  const { integer } = props;
  drag = {
    id: event.pointerId,
    x: event.clientX,
    initial: value,
    offset: 0,
    sent: value,
    units: props.sensitivity,
    step: props.step,
    min: props.min ?? (integer ? Number.MIN_SAFE_INTEGER : -Number.MAX_VALUE),
    max: props.max ?? (integer ? Number.MAX_SAFE_INTEGER : Number.MAX_VALUE),
    integer,
    target,
    view: target.ownerDocument.defaultView,
    input,
    moved: false,
    locked: false,
  };
}

function lockPointer(gesture) {
  const { target } = gesture;
  const owner = target.ownerDocument;
  if (!target.requestPointerLock || owner.pointerLockElement) return;
  function changed() {
    if (owner.pointerLockElement === target) {
      gesture.locked = true;
      schedulePublish();
    } else if (gesture.locked) {
      stop(true);
    }
  }
  owner.addEventListener("pointerlockchange", changed);
  gesture.unlock = () => {
    owner.removeEventListener("pointerlockchange", changed);
    if (owner.pointerLockElement === target) owner.exitPointerLock();
  };
  const requested = target.requestPointerLock();
  // The button can be released before the browser finishes locking the pointer.
  requested?.then(() => {
    if (drag?.target !== target && owner.pointerLockElement === target) owner.exitPointerLock();
  }).catch(() => {});
}

function publish() {
  frame = null;
  if (preview.value === drag.sent) return;
  drag.sent = preview.value;
  emit("commit", drag.sent);
}

function move(event) {
  if (event.pointerId !== drag?.id) return;
  const delta = drag.locked ? event.movementX : event.clientX - drag.x;
  if (!drag.moved) {
    if (Math.abs(delta) < DragThreshold) return;
    drag.moved = true;
    emit("gesture-start");
    if (drag.input) drag.target.blur();
    if (props.relativePointer && event.pointerType === "mouse" && event.type === "pointermove") lockPointer(drag);
  }
  drag.x = event.clientX;
  if (!delta) return;
  const speed = event.altKey ? 0.1 : event.shiftKey ? 10 : 1;
  const units = drag.units * speed;
  drag.offset += delta * units;
  const bounded = Math.max(drag.min, Math.min(drag.max, drag.initial + drag.offset));
  const index = drag.step ? bounded / drag.step : 0;
  const snapped = drag.step && Number.isFinite(index) ? Math.round(index) * drag.step : bounded;
  const value = drag.integer ? Math.round(snapped) : roundGesture(snapped, drag.step || units);
  preview.value = Math.max(drag.min, Math.min(drag.max, value));
  schedulePublish();
}

const live = () => !props.commitOnRelease && (!props.relativePointer || drag.locked);

function schedulePublish() {
  if (live() && frame === null) frame = drag.view.requestAnimationFrame(publish);
}

function finish(event) {
  if (event.pointerId !== drag?.id) return;
  // Pointer lock replaces pointer capture. The locked target still receives the rest of the gesture.
  if (event.type === "lostpointercapture" && drag.target.ownerDocument.pointerLockElement === drag.target) return;
  const released = event.type === "pointerup";
  if (released && !drag.locked) move(event);
  stop(live() || released);
}

function stop(commit) {
  if (frame !== null) drag.view.cancelAnimationFrame(frame);
  const hadMoved = drag.moved;
  if (commit && hadMoved) publish();
  frame = null;
  const { unlock } = drag;
  drag = null;
  preview.value = null;
  unlock?.();
  if (hadMoved) emit("gesture-end");
}

onBeforeUnmount(() => {
  if (drag) stop(false);
});
</script>

<template>
  <div class="number-drag" :class="{ dragging: preview !== null }"
    :title="commitOnRelease ? t('number_drag.release', null, 'Apply on release. Alt for fine, Shift for fast') : t('number_drag.live', null, 'Drag to change. Alt for fine, Shift for fast')"
    @pointerdown="start" @pointermove="move" @pointerup="finish" @pointercancel="finish" @lostpointercapture="finish">
    <span v-if="label" class="number-drag-handle" aria-hidden="true">{{ label }}</span>
    <ValueInput
      :type="integer ? 'int' : 'float'"
      :aria-label="label"
      :value="preview ?? value"
      :parse="parse"
      @commit="emit('commit', $event)"
      @invalid="emit('invalid', $event)"
    />
  </div>
</template>
