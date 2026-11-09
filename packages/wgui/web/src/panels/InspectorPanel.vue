<script>
import { SlidersHorizontal } from "lucide-vue-next";

export const panel = { kind: "inspector", title: "Инспектор", icon: SlidersHorizontal };
</script>

<script setup>
import { computed, ref, watch } from "vue";
import { client } from "../client.js";
import { useClient } from "../useClient.js";
import ActionRow from "./ActionRow.vue";
import ParamRow from "./ParamRow.vue";

const state = useClient();
const node = ref(null);
const error = ref(null);
let latest = 0;

const params = computed(() => node.value?.exports.filter((entry) => entry.kind === "param") ?? []);
const actions = computed(() => node.value?.exports.filter((entry) => entry.kind === "action") ?? []);

watch(
  () => [state.value.selected, state.value.revision, state.value.connected],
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
  <div v-else :key="node.id" class="inspector">
    <header>
      <b>{{ node.name || "root" }}</b>
      <span>{{ node.implementation || node.type }}</span>
      <code>{{ node.path }}</code>
    </header>
    <section v-if="params.length">
      <h4>Параметры</h4>
      <ParamRow v-for="entry in params" :key="entry.id" :entry="entry" />
    </section>
    <section v-if="actions.length">
      <h4>Действия</h4>
      <ActionRow v-for="entry in actions" :key="entry.id" :entry="entry" />
    </section>
    <p v-if="!node.exports.length" class="hint">У узла нет параметров и действий</p>
  </div>
</template>
