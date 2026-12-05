<script setup>
import { ref } from "vue";

// A channel of the picker: typed, the wheel or Shift+Up/Down; clamped to [0, max].
const props = defineProps({ label: String, value: Number, max: Number });
const emit = defineEmits(["change"]);
const draft = ref(null);

const set = (next) => emit("change", Math.max(0, Math.min(props.max, Math.round(next))));
function edit(event) {
  draft.value = event.target.value;
  const text = draft.value.trim();
  if (text !== "" && Number.isFinite(Number(text))) set(Number(text));
}
function step(event, sign) {
  if (event.target.readOnly) return;
  event.preventDefault();
  draft.value = null;
  set(Math.round(props.value) + sign * (event.shiftKey ? 10 : 1));
}
</script>

<template>
  <label class="channel">
    <span>{{ label }}</span>
    <input
      type="text"
      :value="draft ?? Math.round(value)"
      @input="edit"
      @blur="draft = null"
      @keydown.enter="$event.target.blur()"
      @keydown.shift.up="step($event, 1)"
      @keydown.shift.down="step($event, -1)"
      @wheel="step($event, $event.deltaY < 0 ? 1 : -1)"
    />
  </label>
</template>
