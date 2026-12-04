<script setup>
import { useLocale } from "./locale.js";

defineProps({ dock: Object });
const { t } = useLocale("wgui", "shell");
</script>

<template>
  <div class="area-layer" :class="{ resizing: dock.held.value }">
    <div
      v-for="empty in dock.empties.value"
      :key="empty.id"
      class="area-empty"
      :class="{ over: dock.hovered.value === empty.id }"
      :style="{ left: `${empty.x}px`, top: `${empty.y}px`, width: `${empty.w}px`, height: `${empty.h}px` }"
      @dragover.prevent="dock.hovered.value = empty.id"
      @dragleave="dock.hovered.value = null"
      @drop.prevent="dock.dropInto(empty)"
    />
    <div
      v-for="line in dock.dividers.value"
      :key="`${line.axis}|${line.pos}|${line.start}`"
      class="area-divider"
      :class="line.axis"
      :style="line.axis === 'x' ? { left: `${line.pos}px`, top: `${line.start}px`, height: `${line.end - line.start}px` } : { top: `${line.pos}px`, left: `${line.start}px`, width: `${line.end - line.start}px` }"
    />
    <div
      v-for="chain in dock.sashes.value"
      :key="dock.sashKey(chain)"
      class="area-sash"
      :class="[chain.axis, { held: dock.isHeld(chain) }]"
      :style="chain.axis === 'x' ? { left: `${chain.pos - 2}px`, top: `${chain.start}px`, height: `${chain.end - chain.start}px` } : { top: `${chain.pos - 2}px`, left: `${chain.start}px`, width: `${chain.end - chain.start}px` }"
      :title="t('area.sash_title', null, 'Drag to resize · Ctrl to detach highlighted panels · Shift across junctions')"
      @pointerdown="dock.startSash(chain, $event)"
    />
    <div
      v-for="corner in dock.corners.value"
      :key="`${corner.x.pos},${corner.y.pos}`"
      class="area-corner"
      :title="t('area.corner_title', null, 'Drag to move both lines')"
      :style="{ left: `${corner.x.pos - 5}px`, top: `${corner.y.pos - 5}px` }"
      @pointerdown="dock.startCorner(corner, $event)"
    />
  </div>
</template>
