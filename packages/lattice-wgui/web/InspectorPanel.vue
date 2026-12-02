<script>
import { SlidersHorizontal } from "lucide-vue-next";

export const panel = { kind: "inspector", title: "Инспектор", icon: SlidersHorizontal };
</script>

<script setup>
import { computed, ref, watch } from "vue";
import { client, useClient } from "wgui";
import ActionRow from "./ActionRow.vue";
import { overrides, saveVariant } from "./config.js";
import ParamRow from "./controls/ParamRow.vue";

const state = useClient();
const node = ref(null);
const error = ref(null);
let latest = 0;

const params = computed(() => node.value?.exports.filter((entry) => {
  if (entry.kind !== "param") return false;
  const choices = entry.rules?.choices;
  // A single already selected choice offers no operation. Links remain editable, and new alternatives reveal it.
  return entry.link || choices?.length !== 1 || entry.value !== choices[0];
}) ?? []);
const actions = computed(() => node.value?.exports.filter((entry) => entry.kind === "action") ?? []);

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
    if (selected === null || !connected) return;
    const request = ++latest;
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
  <p v-if="state.selected === null" class="hint">Выберите узел в дереве</p>
  <p v-else-if="error" class="hint error">{{ error }}</p>
  <p v-else-if="!node" class="hint">Загрузка…</p>
  <div v-else :key="node.id" class="inspector wgui-panel-content">
    <header>
      <b>{{ node.name || "root" }}</b>
      <span>{{ node.implementation || node.type }}</span>
      <code>{{ node.path }}</code>
    </header>
    <div v-if="section" class="variant">
      <span>Изменено: {{ section.count }} — не в конфиге</span>
      <template v-if="variantName === null">
        <button @click="variantName = ''">Сохранить как вариант…</button>
      </template>
      <form v-else class="wgui-panel-toolbar" @submit.prevent="save">
        <input v-model="variantName" placeholder="имя варианта" autofocus @keydown.esc="variantName = null" />
        <button type="submit" :disabled="!variantName.trim()">Сохранить</button>
      </form>
      <p v-if="saveError" class="error">{{ saveError }}</p>
    </div>
    <section v-if="params.length" class="wgui-panel-section">
      <h4>Параметры</h4>
      <ParamRow v-for="entry in params" :key="entry.id" :entry="entry" />
    </section>
    <section v-if="actions.length" class="wgui-panel-section">
      <h4>Действия</h4>
      <ActionRow v-for="entry in actions" :key="entry.id" :entry="entry" />
    </section>
    <p v-if="!params.length && !actions.length" class="hint">У узла нет доступных настроек и действий</p>
  </div>
</template>
