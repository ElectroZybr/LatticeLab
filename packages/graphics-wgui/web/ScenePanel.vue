<script lang="ts">
import { Box } from "lucide-vue-next";

const Source = "Graphics-wgui::Frames";
export const panel = { kind: "scene", title: "Scene", icon: Box, underlay: true, frames: Source, historyStack: "scene" };
</script>

<script setup lang="ts">
import { computed } from "vue";
import { FrameView, useChild, useLocale, usePanel, useParam } from "wgui";

// The scene in a panel: its frames and, over them, the camera of its viewport. Graphics-wgui depends on Graphics, so
// the panel may know the viewport owned by `frames-<panel>`.
const view = usePanel();
const { t } = useLocale("graphics-wgui", "scene");
const frames = useChild(view.node, () => ({ name: `frames-${view.id}` }));
const viewport = useChild(frames, { type: "Viewport" });
const camera = useParam<string>(viewport, "camera");
const choices = computed(() => camera.rules?.choices ?? []);
const error = computed(() => frames.error ?? viewport.error ?? camera.error);

function choose(event: Event): void {
  const field = event.currentTarget as HTMLSelectElement;
  void camera.set(field.value).then((accepted) => {
    if (!accepted) field.value = camera.value ?? "";
  });
}
</script>

<template>
  <FrameView :area="view.id" panel :source="Source">
    <label v-if="choices.length">
      {{ t("camera") }}
      <select :value="camera.value ?? ''" @change="choose">
        <option v-for="choice in choices" :key="String(choice)">{{ choice }}</option>
      </select>
    </label>
    <span v-if="error" class="error" role="alert">{{ error }}</span>
  </FrameView>
</template>
