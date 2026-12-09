<script setup>
import Icon from "./Icon.vue";
import { useLocale } from "./locale.js";
// Buttons of a frameless window; `target` is the window they control, a panel may live in another one.
const props = defineProps({ target: Object });
const controls = () => props.target.wguiWindow;
const { t } = useLocale("wgui", "shell");
</script>

<template>
  <div v-if="target.wguiWindow" class="window-controls">
    <button class="header-action" :aria-label="t('window.minimize')" @click="controls().minimize()">–</button>
    <button class="header-action" :aria-label="t('window.maximize')" @click="controls().maximize()"><Icon name="maximize" /></button>
    <button class="header-action close" :aria-label="t('window.close')" @click="controls().close()">×</button>
  </div>
</template>
