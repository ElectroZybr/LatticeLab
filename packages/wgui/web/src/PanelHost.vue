<script setup lang="ts">
import type { Component } from "vue";
import { providePanel, type PanelRecord } from "./panel/panel.ts";

// The view of an open panel with its context: `usePanel()` inside it answers for this record.
const props = defineProps<{ record: PanelRecord; view: Component }>();
providePanel(() => props.record);
</script>

<template>
  <component :is="props.view" />
</template>
