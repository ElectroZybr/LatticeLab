<script>
import { Box } from "lucide-vue-next";

const Source = "Graphics-wgui::Frames";
export const panel = { kind: "scene", title: "Scene", icon: Box, underlay: true, frames: Source, historyStack: "scene" };
</script>

<script setup>
import { computed, ref, watch } from "vue";
import { client, FrameView, useClient, useLocale } from "wgui";

// The scene in a panel: its frames and, over them, the camera of its viewport. Graphics-wgui depends on Graphics, so
// the panel may know the viewport owned by `frames-<panel>`.
const props = defineProps({ panel: { type: String, required: true } });
const state = useClient();
const { t } = useLocale("graphics-wgui", "scene");
const source = computed(() => state.value.nodes.find((node) => node.name === `frames-${props.panel}`)?.id);
const viewport = computed(() =>
  source.value === undefined
    ? undefined
    : state.value.nodes.find((node) => node.parent === source.value && node.type === "Viewport")?.id
);
const camera = ref(null);
const value = ref(null);
const error = ref(null);

watch([viewport, () => state.value.connected, () => state.value.revision], async ([id, connected], [previous], onCleanup) => {
  if (id !== previous || !connected) camera.value = null;
  if (id === undefined || !connected) return;
  let active = true;
  onCleanup(() => { active = false; });
  const node = await client.request("node", { id }).catch(() => null);
  if (active) camera.value = node?.exports.find((entry) => entry.kind === "param" && entry.name === "camera") ?? null;
}, { immediate: true });

watch(() => camera.value?.id, (id, _, onCleanup) => {
  error.value = null;
  value.value = camera.value?.value ?? null;
  if (id !== undefined) onCleanup(client.watch(id, (next) => { value.value = next; }));
}, { immediate: true });

async function choose(event) {
  const field = event.currentTarget;
  const id = camera.value.id;
  try {
    await client.request("set", { id, value: field.value });
    if (camera.value?.id === id) error.value = null;
  } catch (failure) {
    if (camera.value?.id !== id) return;
    field.value = value.value ?? "";
    error.value = failure.message;
  }
}
</script>

<template>
  <FrameView :area="props.panel" panel :source="Source">
    <label v-if="camera?.rules?.choices?.length">
      {{ t("camera") }}
      <select :value="value ?? ''" @change="choose">
        <option v-for="choice in camera.rules.choices" :key="choice">{{ choice }}</option>
      </select>
    </label>
    <span v-if="error" class="error" role="alert">{{ error }}</span>
  </FrameView>
</template>
