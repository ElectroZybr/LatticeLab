<script setup>
import { computed } from "vue";
import ColorSwatch from "./ColorSwatch.vue";
import ValueInput from "./ValueInput.vue";
import { hexColor } from "./format.js";

// A color written as text: "#rrggbb", maybe with the flags of a style ("#7aa2f7 bold"). The picker changes the color
// and keeps the rest; the field edits the whole text.
const props = defineProps({ value: String });
const emit = defineEmits(["commit", "invalid"]);

const color = computed(() => hexColor(props.value) ?? "#000000");
</script>

<template>
  <div class="color">
    <ColorSwatch :color="color" @pick="emit('commit', value.replace(/^#[0-9a-f]{6}/i, $event))" />
    <ValueInput type="string" :value="value" @commit="emit('commit', $event)" @invalid="emit('invalid', $event)" />
  </div>
</template>
