<script setup>
import { Link2 } from "lucide-vue-next";
import { computed, ref, watch } from "vue";
import { client, FloatingPanel, useLocale } from "wgui";

const props = defineProps({ id: Number, name: String, count: Number });
const emit = defineEmits(["navigate"]);
const { t } = useLocale("lattice-wgui", "inspector");
const anchor = ref(null);
const open = ref(false);
const references = ref(null);
const error = ref(null);
const title = computed(() => t("references.show", { count: props.count }, "Show links ({count})"));

watch([open, () => props.count], async ([show], _, onCleanup) => {
  if (!show) return;
  let current = true;
  onCleanup(() => { current = false; });
  references.value = null;
  error.value = null;
  try {
    const result = await client.request("references", { id: props.id });
    if (current) references.value = result;
  } catch (failure) {
    if (current) error.value = failure.message;
  }
});

function close(reason) {
  open.value = false;
  if (reason === "escape") anchor.value?.focus({ preventScroll: true });
}

function navigate(reference) {
  close();
  emit("navigate", reference);
}
</script>

<template>
  <button ref="anchor" type="button" class="reference-count" :title="title" :aria-label="title"
    aria-haspopup="dialog" :aria-expanded="open" @click="open = !open">
    <Link2 :size="14" aria-hidden="true" />{{ count }}
  </button>
  <FloatingPanel v-if="open && anchor" :anchor="anchor" :title="t('references.title', { name }, 'Links to {name}')"
    position-key="param-references" class="param-references-popup" @dismiss="close">
    <p v-if="error" class="error">{{ error }}</p>
    <p v-else-if="!references" class="hint" role="status">{{ t("loading", null, "Loading…") }}</p>
    <p v-else-if="!references.length" class="hint">{{ t("references.empty", null, "No links") }}</p>
    <ul v-else class="param-reference-list">
      <li v-for="reference in references" :key="reference.id">
        <button type="button" :title="reference.path" @click="navigate(reference)">
          <span>{{ reference.name }}</span>
          <code>{{ reference.path.slice(0, reference.path.lastIndexOf("/")) || "/" }}</code>
        </button>
      </li>
    </ul>
  </FloatingPanel>
</template>
