import { computed, reactive, watch } from "vue";
import { client, notifySystem, revealPanel, useClient } from "wgui";

const DefaultTimeoutSec = 3;

const watchedParams = [
  "totalCount",
  "unreadCount",
  "unreadWarnings",
  "unreadErrors",
  "activeCount",
  "limit",
];

const actionNames = ["active", "dismiss", "dismissAll"];

let initialized = false;
let resolveSeq = 0;
let uiResolveSeq = 0;
let activeSeq = 0;
let unsubs = [];
let uiUnsubs = [];
const autoTimers = new Map();
const systemSent = new Set();

export const journalStore = reactive({
  nodeId: null,
  connected: false,
  timeout: DefaultTimeoutSec,
  params: {},
  paramIds: {},
  actionIds: {},
  activeItems: [],
});

function clearWatches() {
  for (const stop of unsubs) stop();
  unsubs = [];
  journalStore.paramIds = {};
  journalStore.actionIds = {};
  journalStore.params = {};
}

function clearUiWatches() {
  for (const stop of uiUnsubs) stop();
  uiUnsubs = [];
  journalStore.timeout = DefaultTimeoutSec;
}

function clearTimers() {
  for (const id of autoTimers.values()) clearTimeout(id);
  autoTimers.clear();
}

function scheduleAutoDismiss(items) {
  const timeoutMs = Math.round(journalStore.timeout * 1000);
  if (timeoutMs <= 0) clearTimers();

  const keys = new Set();
  for (const item of items) {
    const key = `${item.id}:${item.count ?? 1}`;
    keys.add(key);

    if (item.systemNotified && !systemSent.has(key)) {
      systemSent.add(key);
      notifySystem({
        title: item.source ? `[${item.source}] ${item.level}` : String(item.level ?? "Journal"),
        body: item.text ?? "",
      });
    }

    if (timeoutMs <= 0 || autoTimers.has(key)) continue;
    autoTimers.set(
      key,
      setTimeout(() => {
        autoTimers.delete(key);
        void dismiss(item.id);
      }, timeoutMs),
    );
  }

  for (const [key, timer] of autoTimers) {
    if (!keys.has(key)) {
      clearTimeout(timer);
      autoTimers.delete(key);
    }
  }
}

export async function refreshActive() {
  const actionId = journalStore.actionIds.active;
  if (!journalStore.connected || actionId === undefined) return;
  const seq = ++activeSeq;
  try {
    const [items] = await client.request("invoke", { id: actionId, args: [] });
    if (seq !== activeSeq) return;
    const list = Array.isArray(items) ? items : [];
    journalStore.activeItems = list;
    scheduleAutoDismiss(list);
  } catch {}
}

export async function dismiss(id) {
  const actionId = journalStore.actionIds.dismiss;
  if (actionId === undefined) return;
  journalStore.activeItems = journalStore.activeItems.filter((item) => item.id !== id);
  try {
    await client.request("invoke", { id: actionId, args: [id] });
  } catch {}
}

export async function dismissAll() {
  const actionId = journalStore.actionIds.dismissAll;
  if (actionId === undefined) return;
  journalStore.activeItems = [];
  clearTimers();
  try {
    await client.request("invoke", { id: actionId, args: [] });
  } catch {}
}

export function openJournalPanel() {
  revealPanel("journal", { open: true, focus: true });
}

export function useJournalStore() {
  if (!initialized) {
    initialized = true;
    const state = useClient();
    const journalNode = computed(() => state.value.nodes.find((node) => node.type === "Journal")?.id ?? null);
    const uiNode = computed(() => state.value.nodes.find((node) => node.type === "Journal-wgui")?.id ?? null);

    watch(
      [() => state.value.connected, journalNode],
      async ([connected, nodeId]) => {
        const seq = ++resolveSeq;
        journalStore.connected = Boolean(connected);
        journalStore.nodeId = nodeId;
        clearWatches();
        if (!connected || nodeId === null) {
          journalStore.activeItems = [];
          clearTimers();
          return;
        }
        try {
          const info = await client.request("node", { id: nodeId });
          if (seq !== resolveSeq) return;
          const exportsList = info?.exports ?? [];
          for (const entry of exportsList) {
            if (entry.kind === "param" && watchedParams.includes(entry.name)) {
              journalStore.paramIds[entry.name] = entry.id;
              unsubs.push(
                client.watch(entry.id, (val) => {
                  journalStore.params[entry.name] = val;
                  if (entry.name === "activeCount" || entry.name === "totalCount") void refreshActive();
                }),
              );
            } else if (entry.kind === "action" && actionNames.includes(entry.name)) {
              journalStore.actionIds[entry.name] = entry.id;
            }
          }
          void refreshActive();
        } catch {}
      },
      { immediate: true },
    );

    watch(
      [() => state.value.connected, uiNode],
      async ([connected, uiId]) => {
        const seq = ++uiResolveSeq;
        clearUiWatches();
        if (!connected || uiId === null) return;
        try {
          const info = await client.request("node", { id: uiId });
          if (seq !== uiResolveSeq) return;
          const timeoutExport = (info?.exports ?? []).find(
            (entry) => entry.kind === "param" && entry.name === "timeout",
          );
          if (!timeoutExport) return;
          uiUnsubs.push(
            client.watch(timeoutExport.id, (val) => {
              const parsed = Number(val);
              journalStore.timeout = Number.isFinite(parsed) && parsed >= 0 ? parsed : DefaultTimeoutSec;
              clearTimers();
              if (journalStore.activeItems.length) scheduleAutoDismiss(journalStore.activeItems);
            }),
          );
        } catch {}
      },
      { immediate: true },
    );
  }
  return journalStore;
}
