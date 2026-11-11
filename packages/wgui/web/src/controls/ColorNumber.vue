<script setup>
import { ref } from "vue";

// A channel of the picker: typed, the wheel or the arrows (Shift — by ten); clamped to [0, max].
const props = defineProps({ label: String, value: Number, max: Number });
const emit = defineEmits(["change"]);
const draft = ref(null);

const set = (next) => emit("change", Math.max(0, Math.min(props.max, Math.round(next))));
function finish() {
  if (draft.value === null) return;
  const text = draft.value.trim();
  draft.value = null;
  if (text !== "" && Number.isFinite(Number(text))) set(Number(text));
}
function step(event, sign) {
  event.preventDefault();
  set(Math.round(props.value) + sign * (event.shiftKey ? 10 : 1));
}
</script>

<template>
  <label class="channel">
    <span>{{ label }}</span>
    <input
      type="text"
      :value="draft ?? Math.round(value)"
      @input="draft = $event.target.value"
      @blur="finish"
      @keydown.enter="finish"
      @keydown.up="step($event, 1)"
      @keydown.down="step($event, -1)"
      @wheel="step($event, $event.deltaY < 0 ? 1 : -1)"
    />
  </label>
</template>
