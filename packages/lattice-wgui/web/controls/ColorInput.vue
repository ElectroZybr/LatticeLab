<script setup>
import { computed } from "vue";
import { ColorSwatch, hexColor, paletteColors, ValueInput } from "wgui";
import { parseParamInput } from "./paramInput.js";

// A color written as text: "#rrggbb", maybe with the flags of a style ("#7aa2f7 bold"). The picker changes the color
// and keeps the rest; the field edits the whole text.
const props = defineProps({ value: String, link: Object, defer: Boolean });
const emit = defineEmits(["commit", "invalid"]);

const color = computed(() => hexColor(props.value) ?? "#000000");
const linkText = computed(() => props.link ? `&${props.link.name}` : undefined);
const palette = computed(paletteColors);
let initialValue;

function open() {
  initialValue = linkText.value ?? props.value;
}

function pick(hex) {
  emit("commit", props.value.replace(/^#[0-9a-f]{6}/i, hex));
}
</script>

<template>
  <div class="color">
    <ColorSwatch
      :color="color"
      :colors="palette"
      :live="!defer && !link?.broken"
      @open="open"
      @pick="pick"
      @cancel="emit('commit', initialValue)"
    />
    <ValueInput
      :class="{ linked: link, broken: link?.broken }"
      type="string"
      :value="value"
      :text="linkText"
      :parse="parseParamInput"
      :title="link ? `${link.broken ? 'ссылка оборвана, последнее значение' : 'значение'}: ${value}; своё значение снимает ссылку` : undefined"
      @commit="emit('commit', $event)"
      @invalid="emit('invalid', $event)"
    />
  </div>
</template>
