<script setup lang="ts">
import { AlertCircle, AlertTriangle, CheckCircle2, Info, Link2, SlidersHorizontal, X } from "lucide-vue-next";
import { computed, onBeforeUnmount, shallowRef, watch } from "vue";
import { FloatingPanel, notifySystem, useAction, useLocale, useNode, useParam, useSelection } from "wgui";
import { journalRows, type JournalRow } from "./journalRow.ts";

defineProps<{ packageName?: string; ready?: boolean }>();

const MaxVisible = 5;
const DefaultTimeoutSec = 3;
const { t } = useLocale("journal-wgui", "journal");
const { t: tControls } = useLocale("wgui", "controls");
const selection = useSelection();
const showPanel = useAction(useNode({ type: "Workspace" }), "show_panel");
const journal = useNode({ type: "Journal" });
const settings = useNode({ type: "Journal-wgui" });
const timeout = useParam<number>(settings, "timeout");
const activeCount = useParam<number>(journal, "activeCount");
const totalCount = useParam<number>(journal, "totalCount");
const active = useAction(journal, "active");
const dismissAction = useAction(journal, "dismiss");
const items = shallowRef<JournalRow[]>([]);

const visibleItems = computed(() => items.value.slice(-MaxVisible).reverse());
const hiddenCount = computed(() => Math.max(0, items.value.length - MaxVisible));
const levelIcons: Record<string, unknown> = { exception: AlertCircle, error: AlertCircle, warning: AlertTriangle, ok: CheckCircle2 };
const Transient = new Set(["trace", "info", "ok", "action"]);

let request = 0;
watch([() => active.ready, () => activeCount.value, () => totalCount.value], async () => {
  const mine = ++request;
  const next = active.ready ? await active.invoke().then(([list]) => journalRows(list), () => []) : [];
  if (mine === request) items.value = next;
}, { immediate: true });

// Each message is dismissed `timeout` seconds after it appears or repeats; system notifications go out once.
const timers = new Map<string, ReturnType<typeof setTimeout>>();
const notified = new Set<string>();
watch([items, () => timeout.value], ([list, seconds]) => {
  const delayMs = Math.round((seconds ?? DefaultTimeoutSec) * 1000);
  const keys = new Set(list.map((item) => `${item.id}:${item.count}`));
  for (const [key, timer] of timers) {
    if (keys.has(key) && delayMs > 0) continue;
    clearTimeout(timer);
    timers.delete(key);
  }
  for (const item of list) {
    const key = `${item.id}:${item.count}`;
    if (item.systemNotified && !notified.has(key)) {
      notified.add(key);
      notifySystem({ title: item.source ? `[${item.source}] ${item.level}` : item.level, body: item.text });
    }
    if (delayMs > 0 && !timers.has(key)) timers.set(key, setTimeout(() => dismiss(item.id), delayMs));
  }
});
onBeforeUnmount(() => timers.forEach(clearTimeout));

function dismiss(id: number): void {
  items.value = items.value.filter((item) => item.id !== id);
  dismissAction.invoke(id).catch(() => {});
}

function openJournal(): void {
  void showPanel.invoke("journal", "activity", "main").catch(() => {});
}

function openDetails(item: JournalRow): void {
  openJournal();
  if (Transient.has(item.level)) dismiss(item.id);
}

function openSettings(): void {
  selection.select(journal.id);
  void showPanel.invoke("inspector", "details", "main").catch(() => {});
}
</script>

<template>
  <FloatingPanel
    v-if="ready && items.length > 0"
    v-slot="{ fixed, attach }"
    anchor="bottom-right"
    position-key="journal.notifications"
    :show-header="false"
    :package-name="packageName ?? ''"
    :title="t('notifications.title')"
    :dismiss-on-outside="false"
    :dismiss-on-escape="false"
    :autofocus="false"
    class="journal-notifications"
  >
    <div class="journal-toast-list">
      <div
        v-for="(item, index) in visibleItems"
        :key="item.id"
        class="journal-toast"
        :class="`level-${item.level}`"
        @click="openDetails(item)"
      >
        <div class="journal-toast-icon">
          <component :is="levelIcons[item.level] ?? Info" :size="14" />
        </div>
        <div class="journal-toast-body">
          <div class="journal-toast-meta">
            <span class="journal-toast-source">{{ item.source || "System" }}</span>
            <span v-if="item.count > 1" class="journal-count-badge">×{{ item.count }}</span>
            <span class="journal-toast-time">{{ item.time }}</span>
            <button
              v-if="index === 0 && journal.id !== null"
              type="button"
              class="journal-toast-btn wgui-ghost-btn"
              :title="t('panel.inspect')"
              :aria-label="t('panel.inspect')"
              @click.stop="openSettings()"
            >
              <SlidersHorizontal :size="13" />
            </button>
            <button
              v-if="index === 0 && fixed"
              type="button"
              class="journal-toast-btn wgui-ghost-btn"
              :title="tControls('floating.attach_anchor')"
              :aria-label="tControls('floating.attach_anchor')"
              @click.stop="attach()"
            >
              <Link2 :size="13" />
            </button>
            <button
              type="button"
              class="journal-toast-btn wgui-ghost-btn"
              :title="t('notifications.dismiss')"
              :aria-label="t('notifications.dismiss')"
              @click.stop="dismiss(item.id)"
            >
              <X :size="13" />
            </button>
          </div>
          <div class="journal-toast-text">{{ item.text }}</div>
          <div v-if="item.code || item.location" class="journal-toast-detail">
            <span v-if="item.code" class="journal-code">{{ item.code }}</span>
            <span v-if="item.location">{{ item.location }}</span>
          </div>
        </div>
      </div>
    </div>

    <button v-if="hiddenCount > 0" type="button" class="journal-toast-more" @click="openJournal()">
      {{ t("notifications.more", { count: hiddenCount }) }}
    </button>
  </FloatingPanel>
</template>
