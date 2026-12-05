<script setup>
import TitleBarAction from "./TitleBarAction.vue";
import TitleBarMenu from "./TitleBarMenu.vue";

defineProps({
  items: { type: Array, default: () => [] },
  context: { type: Object, required: true },
  openCategory: { type: [Number, String, Object], default: null },
  actionSize: { type: Number, default: 15 },
  actionClass: { type: String, default: "" },
  menuClass: { type: String, default: "" },
});

const emit = defineEmits(["update:openCategory"]);
</script>

<template>
  <template v-for="item in items" :key="item.id">
    <div v-if="item.kind === 'category'" :data-wgui-titlebar-item="item.id" :class="menuClass">
      <TitleBarMenu :category="item" :context="context" :expanded="openCategory === item.id"
        @update:expanded="emit('update:openCategory', item.id, $event)" />
    </div>
    <TitleBarAction v-else-if="item.kind === 'action'" :action="item" :ready="context.ready"
      :context="context" :size="actionSize" :class="actionClass" />
    <div v-else-if="item.kind === 'widget'" :data-wgui-package="item.packageName" :data-wgui-titlebar-item="item.id">
      <component :is="item.view" :context="{ ...context, widgetId: item.id }" />
    </div>
  </template>
</template>
