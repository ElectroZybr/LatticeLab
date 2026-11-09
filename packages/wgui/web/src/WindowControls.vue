<script setup>
// Buttons of a frameless window; `target` is the window they control, a panel may live in another one.
const props = defineProps({ target: Object });
const controls = () => props.target.wguiWindow;
</script>

<template>
  <div v-if="target.wguiWindow" class="window-controls">
    <button aria-label="Свернуть" @click="controls().minimize()">–</button>
    <button aria-label="Развернуть" @click="controls().maximize()">□</button>
    <button class="close" aria-label="Закрыть" @click="controls().close()">×</button>
  </div>
</template>
