<script setup>
import { AlertCircle, AlertTriangle, CheckCircle2, Info, Link2, SlidersHorizontal, X } from "lucide-vue-next";
import { computed } from "vue";
import { client, FloatingPanel, revealPanel, useLocale } from "wgui";
import { dismiss, openJournalPanel, useJournalStore } from "./journalStore.js";

defineProps({
  packageName: { type: String, default: "" },
  ready: { type: Boolean, default: false },
});

const MaxVisible = 5;
const { t } = useLocale("journal-wgui", "journal");
const { t: tControls } = useLocale("wgui", "controls");
const store = useJournalStore();

const totalActive = computed(() => store.activeItems.length);
const visibleItems = computed(() => store.activeItems.slice(-MaxVisible).reverse());
const hiddenCount = computed(() => Math.max(0, totalActive.value - MaxVisible));

const levelIcons = {
  exception: AlertCircle,
  error: AlertCircle,
  warning: AlertTriangle,
  ok: CheckCircle2,
};

function iconFor(level) {
  return levelIcons[level] ?? Info;
}

function openDetails(item) {
  openJournalPanel();
  if (item.level === "trace" || item.level === "info" || item.level === "ok" || item.level === "action") {
    void dismiss(item.id);
  }
}

function openSettings() {
  if (store.nodeId === null) return;
  client.select(store.nodeId);
  revealPanel("inspector", { open: true, focus: true });
}
</script>

<template>
  <FloatingPanel
    v-if="ready && totalActive > 0"
    v-slot="{ fixed, attach }"
    anchor="bottom-right"
    position-key="journal.notifications"
    :show-header="false"
    :package-name="packageName"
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
          <component :is="iconFor(item.level)" :size="14" />
        </div>
        <div class="journal-toast-body">
          <div class="journal-toast-meta">
            <span class="journal-toast-source">{{ item.source || "System" }}</span>
            <span v-if="item.count > 1" class="journal-count-badge">×{{ item.count }}</span>
            <span class="journal-toast-time">{{ item.time }}</span>
            <button
              v-if="index === 0 && store.nodeId !== null"
              type="button"
              class="journal-toast-btn"
              :title="t('panel.inspect')"
              :aria-label="t('panel.inspect')"
              @click.stop="openSettings()"
            >
              <SlidersHorizontal :size="13" />
            </button>
            <button
              v-if="index === 0 && fixed"
              type="button"
              class="journal-toast-btn"
              :title="tControls('floating.attach_anchor')"
              :aria-label="tControls('floating.attach_anchor')"
              @click.stop="attach()"
            >
              <Link2 :size="13" />
            </button>
            <button
              type="button"
              class="journal-toast-btn"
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

    <button
      v-if="hiddenCount > 0"
      type="button"
      class="journal-toast-more"
      @click="openJournalPanel()"
    >
      {{ t("notifications.more", { count: hiddenCount }) }}
    </button>
  </FloatingPanel>
</template>
