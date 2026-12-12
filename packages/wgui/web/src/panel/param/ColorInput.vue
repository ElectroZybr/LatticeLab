<script setup lang="ts">
import { computed } from "vue";
import type { ExportId, LatticeValue } from "../../../packages/lattice-sdk/src/index.ts";
import ColorSwatch from "../../controls/ColorSwatch.vue";
import ValueInput from "../../controls/ValueInput.vue";
import { hexColor } from "../../controls/format.js";
import { paletteColors } from "../../theme.js";
import { parseParamInput } from "./input.ts";
import type { ParamErrorInfo } from "./types.ts";

// A color written as text: "#rrggbb", maybe with the flags of a style ("#7aa2f7 bold"). The picker changes the color
// and keeps the rest; the field edits the whole text.
const props = defineProps<{
  value?: string;
  title?: string;
  source?: ExportId;
  unavailable?: boolean;
}>();

const emit = defineEmits<{
  commit: [value: LatticeValue, initialSource?: ExportId | null];
  invalid: [error: ParamErrorInfo];
  "gesture-start": [];
  "gesture-end": [];
}>();

const color = computed(() => hexColor(props.value) ?? "#000000");
const palette = computed(paletteColors);
let initialValue = "";
let initialSource: ExportId | null = null;

function open(): void {
  initialValue = props.value ?? "";
  initialSource = props.source ?? null;
  emit("gesture-start");
}

function pick(hex: string): void {
  emit("commit", (props.value ?? "").replace(/^#[0-9a-f]{6}/i, hex), initialSource);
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
