<script>
import { SlidersHorizontal } from "lucide-vue-next";

export const panel = { kind: "inspector", group: "details", title: "Inspector", icon: SlidersHorizontal };
</script>

<script setup>
import { computed, onBeforeUnmount, ref, shallowReactive, watch } from "vue";
import { client, useClient, useLocale } from "wgui";
import ActionRow from "./ActionRow.vue";
import { overrides, saveVariant } from "./config.js";
import ParamRow from "./controls/ParamRow.vue";

const state = useClient();
const { t } = useLocale("lattice-wgui", "inspector");
const node = ref(null);
const inspector = ref(null);
const referenceTarget = ref(null);
const error = ref(null);
let latest = 0;
const values = shallowReactive(new Map());
const subscriptions = new Map();

watch(() => node.value?.exports, (entries) => {
  const ids = new Set(entries?.filter(({ kind }) => kind === "param").map(({ id }) => id));
  for (const [id, unsubscribe] of subscriptions) if (!ids.has(id)) {
    unsubscribe();
    subscriptions.delete(id);
    values.delete(id);
  }
  for (const id of ids) if (!subscriptions.has(id)) {
    subscriptions.set(id, client.watch(id, (value, link, referenceCount) =>
      values.set(id, { value, link, ...(referenceCount !== undefined && { referenceCount }) })));
  }
});
onBeforeUnmount(() => {
  ++latest;
  for (const unsubscribe of subscriptions.values()) unsubscribe();
});

const entries = computed(() => node.value?.exports.map((entry) => ({ ...entry, ...values.get(entry.id) })) ?? []);
const targetParam = computed(() =>
  referenceTarget.value?.node === node.value?.id ? referenceTarget.value?.id : undefined);

function navigateReference(reference) {
  referenceTarget.value = reference;
  if (state.value.selected !== reference.node) client.select(reference.node);
}

watch([referenceTarget, targetParam], ([, id]) => {
  if (id === undefined) return;
  const row = inspector.value?.querySelector(`[data-param-id="${id}"]`);
  if (!row) return;
  row.focus({ preventScroll: true });
  row.scrollIntoView({ block: "nearest", inline: "nearest" });
}, { flush: "post" });

const panel = computed(() => node.value?.type === "Panel" && entries.value.some(({ name }) => name === "group"));
const caption = computed(() => {
  if (panel.value) return entries.value.find(({ name }) => name === "kind")?.value;
  return node.value?.implementation || node.value?.type;
});
const params = computed(() => entries.value.filter((entry) => {
  if (entry.kind !== "param") return false;
  if (entry.id === targetParam.value) return true;
  if (panel.value && entry.name === "kind") return false;
  const choices = entry.rules?.choices;
  // A single already selected choice offers no operation. Links remain editable, and new alternatives reveal it.
  return entry.link || entry.referenceCount > 0 || overrides.params.has(entry.id) ||
    choices?.length !== 1 || entry.value !== choices[0];
}));
const actions = computed(() => entries.value.filter((entry) => entry.kind === "action"));

// A section with variants with the user's values below it: they can become a variant of their own.
const section = computed(() => (node.value ? overrides.sections.get(node.value.id) : null));
const variantName = ref(null); // the name being typed, null while not saving
const saveError = ref(null);
async function save() {
  const name = variantName.value?.trim();
  if (!name) return;
  try {
    await saveVariant(section.value.path, name);
    variantName.value = null;
    saveError.value = null;
  } catch (failure) {
    saveError.value = failure.message;
  }
}

watch(
  () => [state.value.selected, state.value.revision, state.value.connected, overrides.saved],
  async ([selected, , connected]) => {
    const request = ++latest;
    if (referenceTarget.value?.node !== selected) referenceTarget.value = null;
    if (node.value?.id !== selected) {
      node.value = null;
      error.value = null;
    }
    if (selected === null || !connected) return;
    try {
      const result = await client.request("node", { id: selected });
      if (request !== latest) return;
      node.value = result;
      error.value = null;
    } catch (failure) {
      if (request !== latest) return;
      node.value = null;
      error.value = failure.message;
    }
  },
  { immediate: true },
);
</script>

<template>
  <p v-if="state.selected === null" class="hint">{{ t("empty_selection", null, "Select a node in the tree") }}</p>
  <p v-else-if="error" class="hint error">{{ error }}</p>
  <p v-else-if="!node" class="hint">{{ t("loading", null, "Loading…") }}</p>
  <div v-else :key="node.id" ref="inspector" class="inspector wgui-panel-content">
    <header>
      <b>{{ node.name || "root" }}</b>
      <span>{{ caption }}</span>
      <code>{{ node.path }}</code>
    </header>
    <div v-if="section" class="variant">
      <span>{{ t("variant.changed", { count: section.count }, "Modified: {count} — not in config") }}</span>
      <template v-if="variantName === null">
        <button @click="variantName = ''">{{ t("variant.save_as", null, "Save as variant…") }}</button>
      </template>
      <form v-else class="wgui-panel-toolbar" @submit.prevent="save">
        <input v-model="variantName" :placeholder="t('variant.name_placeholder', null, 'variant name')" autofocus @keydown.esc="variantName = null" />
        <button type="submit" :disabled="!variantName.trim()">{{ t("variant.save", null, "Save") }}</button>
      </form>
      <p v-if="saveError" class="error">{{ saveError }}</p>
    </div>
    <section v-if="params.length" class="wgui-panel-section">
      <h4>{{ t("section.params", null, "Parameters") }}</h4>
      <ParamRow v-for="entry in params" :key="entry.id" :entry="entry" :reference-target="entry.id === targetParam"
        @navigate="navigateReference" />
    </section>
    <section v-if="actions.length" class="wgui-panel-section">
      <h4>{{ t("section.actions", null, "Actions") }}</h4>
      <ActionRow v-for="entry in actions" :key="entry.id" :entry="entry" />
    </section>
    <p v-if="!params.length && !actions.length" class="hint">{{ t("empty_exports", null, "This node has no available settings or actions") }}</p>
  </div>
</template>
