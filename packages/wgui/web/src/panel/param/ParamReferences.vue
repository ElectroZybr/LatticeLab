<script setup lang="ts">
import { Link2 } from "lucide-vue-next";
import { computed, ref, shallowRef, watch } from "vue";
import type { ExportId, ReferenceEntry } from "../../../packages/lattice-sdk/src/index.ts";
import { client } from "../../client.js";
import FloatingPanel from "../../controls/FloatingPanel.vue";
import { useLocale } from "../../locale.js";
import { messageOf } from "../mirror.ts";

const props = defineProps<{
  id: ExportId;
  name: string;
  count: number;
}>();

const emit = defineEmits<{
  navigate: [reference: ReferenceEntry];
}>();

const { t } = useLocale("wgui", "controls");
const anchor = ref<HTMLElement | null>(null);
const open = ref(false);
const references = shallowRef<ReferenceEntry[] | null>(null);
const error = ref<string | null>(null);
const title = computed(() => t("references.show", { count: props.count }));

watch([open, () => props.count], async ([show], _, onCleanup) => {
  if (!show) return;
  let current = true;
  onCleanup(() => { current = false; });
  references.value = null;
  error.value = null;
  try {
    const result = await client.sdk.references(props.id);
    if (current) references.value = result;
  } catch (failure) {
    if (current) error.value = messageOf(failure);
  }
});

function close(reason?: string): void {
  open.value = false;
  if (reason === "escape") anchor.value?.focus({ preventScroll: true });
}

function navigate(reference: ReferenceEntry): void {
  close();
  emit("navigate", reference);
}
</script>

<template>
  <button ref="anchor" type="button" class="reference-count wgui-ghost-btn" data-focus-slot="references" :title="title" :aria-label="title"
    aria-haspopup="dialog" :aria-expanded="open" @click="open = !open">
    <Link2 :size="14" aria-hidden="true" />{{ count }}
  </button>
  <FloatingPanel v-if="open && anchor" :anchor="anchor" :title="t('references.title', { name })"
    position-key="param-references" class="param-references-popup" @dismiss="close">
    <p v-if="error" class="error">{{ error }}</p>
    <p v-else-if="!references" class="hint" role="status">{{ t("loading") }}</p>
    <p v-else-if="!references.length" class="hint">{{ t("references.empty") }}</p>
    <ul v-else class="param-reference-list">
      <li v-for="reference in references" :key="reference.id">
        <button type="button" class="wgui-row" :title="reference.path" @click="navigate(reference)">
          <span>{{ reference.name }}</span>
          <code>{{ reference.path.slice(0, reference.path.lastIndexOf("/")) || "/" }}</code>
        </button>
      </li>
    </ul>
  </FloatingPanel>
</template>
