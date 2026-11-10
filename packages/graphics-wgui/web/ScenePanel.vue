<script>
import { Box } from "lucide-vue-next";

const Source = "Graphics-wgui::Frames";
export const panel = { kind: "scene", title: "Сцена", icon: Box, underlay: true, frames: Source };
</script>

<script setup>
import { computed, ref, watch } from "vue";
import { client, FrameView, ParamRow, useClient } from "wgui";

// The scene in a panel: its frames and, over them, the camera of its viewport. Graphics-wgui depends on Graphics, so
// the panel may know the viewport: the source of the panel is `frames-<panel>` (Wgui), its viewport under the scene
// `wgui-<source>` (compose.cpp of this package).
const props = defineProps({ panel: { type: String, required: true } });
const state = useClient();
const viewport = computed(() => state.value.nodes.find((node) => node.name === `wgui-frames-${props.panel}` && node.type === "Viewport")?.id);
const camera = ref(null);
watch(viewport, async (id) => {
  camera.value = null;
  if (id === undefined) return;
  const node = await client.request("node", { id }).catch(() => null);
  if (viewport.value === id) camera.value = node?.exports.find((entry) => entry.kind === "param" && entry.name === "camera") ?? null;
}, { immediate: true });
</script>

<template>
  <FrameView :area="props.panel" panel :source="Source">
    <ParamRow v-if="camera?.rules?.choices?.length" :key="camera.id" :entry="camera" />
  </FrameView>
</template>
