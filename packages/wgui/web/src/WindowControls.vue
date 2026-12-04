<script setup>
import { useLocale } from "./locale.js";
// Buttons of a frameless window; `target` is the window they control, a panel may live in another one.
const props = defineProps({ target: Object });
const controls = () => props.target.wguiWindow;
const { t } = useLocale("wgui", "shell");
</script>

<template>
  <div v-if="target.wguiWindow" class="window-controls">
    <button :aria-label="t('window.minimize', null, 'Minimize')" @click="controls().minimize()">–</button>
    <button :aria-label="t('window.maximize', null, 'Maximize')" @click="controls().maximize()">□</button>
    <button class="close" :aria-label="t('window.close', null, 'Close')" @click="controls().close()">×</button>
  </div>
</template>
