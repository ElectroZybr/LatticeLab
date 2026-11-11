<script setup>
import { computed, ref } from "vue";
import { formatValue, parseInput } from "./format.js";

// `text` — what the field shows instead of the value (a link: `&bg`), until edited.
const props = defineProps({ value: null, type: String, width: Number, text: String });
const emit = defineEmits(["commit", "invalid"]);

// Shows the live value until edited; commits on Enter or on leaving the field.
const draft = ref(null);
const shown = computed(() => draft.value ?? props.text ?? formatValue(props.value, props.type));

function finish() {
  if (draft.value === null) return;
  const text = draft.value;
  draft.value = null;
  try {
    // `&name` links the param to another export: not a value of its type.
    emit("commit", text.trimStart().startsWith("&") ? text.trim() : parseInput(text, props.type));
  } catch (failure) {
    emit("invalid", failure);
  }
}
</script>

<template>
  <input
    type="text"
    :style="width ? { width: `${width}px` } : undefined"
    :value="shown"
    @input="draft = $event.target.value"
    @blur="finish"
    @keydown.enter="$event.target.blur()"
    @keydown.esc="draft = null"
  />
</template>
