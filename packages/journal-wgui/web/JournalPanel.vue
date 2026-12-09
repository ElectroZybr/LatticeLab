<script>
import { ScrollText } from "lucide-vue-next";

export const panel = { kind: "journal", group: "activity", title: "Journal", icon: ScrollText };
</script>

<script setup>
import { onBeforeUnmount, shallowRef, watch } from "vue";
import { client, useLocale } from "wgui";
import { useJournalStore } from "./journalStore.js";

const { t } = useLocale("journal-wgui", "journal");
const store = useJournalStore();
const rows = shallowRef([]);

const utf8Decoder = new TextDecoder();
const BinI64 = 5;
const BinUtf8 = 8;

function decodeBinary(view) {
  let pos = 0;
  const align = () => {
    pos = (pos + 7) & ~7;
  };
  view.getUint32(0, true);
  const firstRow = view.getUint32(4, true);
  const rowCount = view.getUint32(8, true);
  const colCount = view.getUint32(12, true);
  pos = 16;
  const colTypes = new Array(colCount);
  for (let c = 0; c < colCount; ++c) colTypes[c] = view.getUint8(pos++);
  align();

  const cols = new Array(colCount);
  for (let c = 0; c < colCount; ++c) {
    if (colTypes[c] === BinI64) {
      const arr = new Array(rowCount);
      for (let r = 0; r < rowCount; ++r) {
        arr[r] = Number(view.getBigInt64(pos, true));
        pos += 8;
      }
      align();
      cols[c] = arr;
    } else if (colTypes[c] === BinUtf8) {
      const offsets = new Uint32Array(rowCount + 1);
      for (let r = 0; r <= rowCount; ++r) {
        offsets[r] = view.getUint32(pos, true);
        pos += 4;
      }
      const poolLen = offsets[rowCount];
      const pool = new Uint8Array(view.buffer, view.byteOffset + pos, poolLen);
      pos += poolLen;
      align();
      const arr = new Array(rowCount);
      for (let r = 0; r < rowCount; ++r) {
        arr[r] = utf8Decoder.decode(pool.subarray(offsets[r], offsets[r + 1]));
      }
      cols[c] = arr;
    } else {
      cols[c] = new Array(rowCount).fill("");
    }
  }

  const parsed = new Array(rowCount);
  for (let r = 0; r < rowCount; ++r) {
    const outIdx = rowCount - 1 - r;
    parsed[outIdx] = {
      id: cols[0]?.[r] ?? firstRow + r,
      time: cols[1]?.[r] ?? "",
      level: cols[2]?.[r] ?? "info",
      source: cols[3]?.[r] ?? "",
      text: cols[4]?.[r] ?? "",
      code: cols[5]?.[r] ?? "",
      location: cols[6]?.[r] ?? "",
      count: cols[7]?.[r] ?? 1,
    };
  }
  return parsed;
}

function sameList(prev, next) {
  if (prev.length !== next.length) return false;
  for (let i = 0; i < prev.length; ++i) {
    const a = prev[i];
    const b = next[i];
    if (a.id !== b.id || a.count !== b.count || a.time !== b.time || a.text !== b.text) return false;
  }
  return true;
}

function applyRows(next) {
  if (!sameList(rows.value, next)) rows.value = next;
}

let stream = null;
let fallbackTimer = null;

function stopStream() {
  stream?.close();
  stream = null;
  if (fallbackTimer) {
    clearInterval(fallbackTimer);
    fallbackTimer = null;
  }
}

async function fetchRowsFallback() {
  if (!store.connected || store.nodeId === null) return;
  try {
    const window = await client.request("rows", {
      id: store.nodeId,
      first: 0,
      count: Math.max(Number(store.params.totalCount ?? 0), 200),
    });
    const list = (window?.rows ?? [])
      .map((row) => ({
        id: row[0],
        time: row[1],
        level: row[2],
        source: row[3],
        text: row[4],
        code: row[5],
        location: row[6],
        count: row[7],
      }))
      .reverse();
    applyRows(list);
  } catch {}
}

function startStream() {
  stopStream();
  if (!store.connected || store.nodeId === null) {
    rows.value = [];
    return;
  }
  const node = store.nodeId;
  const maxRows = Math.max(Number(store.params.limit ?? 500), 500);
  stream = client.dataStream({
    node,
    params: { first: 0, count: maxRows },
    hz: 10,
    onData: (view) => {
      if (store.nodeId !== node) return;
      applyRows(decodeBinary(view));
    },
    onUnsupported: () => {
      void fetchRowsFallback();
      fallbackTimer = setInterval(fetchRowsFallback, 500);
    },
    onClosed: () => {
      if (!fallbackTimer && store.connected && store.nodeId === node) {
        fallbackTimer = setInterval(fetchRowsFallback, 500);
      }
    },
  });
}

watch([() => store.connected, () => store.nodeId, () => store.params.limit], startStream, { immediate: true });
onBeforeUnmount(stopStream);
</script>

<template>
  <section class="journal-panel">
    <div v-if="!rows.length" class="wgui-panel-empty">{{ t("panel.empty") }}</div>

    <div v-else class="journal-list">
      <div
        v-for="row in rows"
        :key="row.id"
        class="wgui-row journal-row"
        :class="`level-${row.level}`"
      >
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
