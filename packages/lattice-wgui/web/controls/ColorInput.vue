<script setup>
import { computed } from "vue";
import { ColorSwatch, hexColor, paletteColors, ValueInput } from "wgui";
import { parseParamInput } from "./paramInput.js";

// A color written as text: "#rrggbb", maybe with the flags of a style ("#7aa2f7 bold"). The picker changes the color
// and keeps the rest; the field edits the whole text.
const props = defineProps({ value: String, title: String, source: Number, unavailable: Boolean });
const emit = defineEmits(["commit", "invalid", "gesture-start", "gesture-end"]);

const color = computed(() => hexColor(props.value) ?? "#000000");
const palette = computed(paletteColors);
let initialValue;
let initialSource;

function open() {
  initialValue = props.value;
  initialSource = props.source ?? null;
  emit("gesture-start");
}

function pick(hex) {
  emit("commit", props.value.replace(/^#[0-9a-f]{6}/i, hex), initialSource);
}
</script>

<template>
  <div class="color" :title="title">
    <span v-if="unavailable" class="swatch" :style="{ background: color }" aria-hidden="true" />
    <ColorSwatch
      v-else
      :color="color"
      :colors="palette"
      @open="open"
      @pick="pick"
      @cancel="emit('commit', initialValue, initialSource)"
      @close="emit('gesture-end')"
    />
    <ValueInput
      type="string"
      :value="value"
      :parse="parseParamInput"
      @commit="emit('commit', $event)"
      @invalid="emit('invalid', $event)"
    />
  </div>
</template>
