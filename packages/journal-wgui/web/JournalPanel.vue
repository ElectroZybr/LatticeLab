<script lang="ts">
import { ScrollText } from "lucide-vue-next";

export const panel = { kind: "journal", group: "activity", title: "Journal", icon: ScrollText };
</script>

<script setup lang="ts">
import { computed } from "vue";
import { useLocale, useNode, useParam, useTable } from "wgui";
import { journalRow } from "./journalRow.ts";

const MinRows = 500;
const { t } = useLocale("journal-wgui", "journal");
const journal = useNode({ type: "Journal" });
const limit = useParam<number>(journal, "limit");
const table = useTable(journal, "entries", () => ({ first: 0, count: Math.max(limit.value ?? MinRows, MinRows) }));
// Newest first.
const rows = computed(() => table.records.map(journalRow).reverse());
const error = computed(() => journal.error ?? table.error);
</script>

<template>
  <section class="journal-panel">
    <div v-if="error" class="wgui-panel-empty error" role="alert">{{ error }}</div>
    <div v-else-if="!rows.length" class="wgui-panel-empty">{{ t("panel.empty") }}</div>

    <div v-else class="journal-list">
      <div v-for="row in rows" :key="row.id" class="wgui-row journal-row" :class="`level-${row.level}`">
        <span class="journal-row-time">{{ row.time }}</span>
        <span class="journal-row-level">{{ row.level }}</span>
        <span class="journal-row-source">{{ row.source }}</span>
        <span class="journal-row-text">
          {{ row.text }}
          <span v-if="row.code" class="journal-code">{{ row.code }}</span>
          <span v-if="row.location" class="journal-location">{{ row.location }}</span>
        </span>
        <span v-if="row.count > 1" class="journal-count-badge">×{{ row.count }}</span>
      </div>
    </div>
  </section>
</template>
