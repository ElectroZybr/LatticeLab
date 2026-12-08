<script setup>
import { FolderTree, Search, SlidersHorizontal, Terminal } from "lucide-vue-next";
import { computed, nextTick, ref, useId, watch } from "vue";
import { client, useClient, useLocale } from "wgui";
import { inspectNode } from "./inspect.js";

const props = defineProps({ context: { type: Object, required: true } });
const { t } = useLocale("lattice-wgui", "search");
const state = useClient();
const icons = { node: FolderTree, param: SlidersHorizontal, action: Terminal };
const input = ref(null);
const list = ref(null);
const query = ref("");
const opened = ref(false);
const waiting = ref(false);
const error = ref(null);
const entries = ref([]);
const active = ref(0);
const listId = useId();
const needle = computed(() => query.value.trim());
const shown = computed(() => opened.value && Boolean(needle.value));
const actionOwner = computed(() => props.context.widgetId ?? state.value.windows.find(({ name }) => name === props.context.windowName)
  ?.titleBar?.widgets.find(({ implementation }) => implementation === "Lattice-wgui::TreeSearch")?.id);
const ready = computed(() => props.context.ready && actionOwner.value !== undefined);
let searchExport;

watch([actionOwner, () => state.value.connected], () => { searchExport = undefined; });

function findExport(owner) {
  return client.request("node", { id: owner }).then(({ exports }) => {
    const action = exports.find(({ kind, name }) => kind === "action" && name === "search");
    if (!action) throw Error(t("unavailable"));
    return action.id;
  });
}

watch([needle, shown, ready, actionOwner], ([text, visible, available, owner], _, cleanup) => {
  entries.value = [];
  active.value = 0;
  error.value = null;
  waiting.value = visible && available;
  if (!waiting.value) return;
  let current = true;
  const view = input.value?.ownerDocument.defaultView ?? window;
  const timer = view.setTimeout(async () => {
    const pending = searchExport ??= findExport(owner);
    try {
      const id = await pending;
      if (!current) return;
      const [matches] = await client.request("invoke", { id, args: [text] });
      if (current) entries.value = matches;
    } catch (failure) {
      if (searchExport === pending) searchExport = undefined;
      if (current) error.value = failure.message;
    } finally {
      if (current) waiting.value = false;
    }
  }, 55);
  cleanup(() => {
    current = false;
    view.clearTimeout(timer);
  });
});

function choose(entry) {
  if (!entry) return;
  const target = input.value?.ownerDocument.defaultView ?? window;
  opened.value = false;
  query.value = "";
  input.value?.blur();
  inspectNode(entry.node, entry.id, target, { focus: true });
}

async function step(event, direction) {
  if (event.currentTarget.readOnly) return;
  event.preventDefault();
  event.stopPropagation();
  const wasShown = shown.value;
  if (direction < 0 && active.value === 0) {
    opened.value = false;
    return;
  }
  opened.value = true;
  const count = entries.value.length;
  if (!wasShown || !count) return;
  active.value = Math.min(count - 1, active.value + direction);
  await nextTick();
  list.value?.querySelector('[aria-selected="true"]')?.scrollIntoView({ block: "nearest" });
}

function confirm() {
  if (shown.value) choose(entries.value[active.value]);
  opened.value = false;
}

function leave(event) {
  if (!event.currentTarget.contains(event.relatedTarget)) opened.value = false;
}
</script>

<template>
  <div class="runtime-search" @focusout="leave">
    <div class="runtime-search-field">
      <Search :size="14" aria-hidden="true" />
      <input ref="input" v-model="query" type="search" role="combobox" aria-autocomplete="list"
        :aria-label="t('label')" :placeholder="t('label')" :aria-expanded="shown" :aria-controls="listId"
        :aria-activedescendant="shown && entries.length ? `${listId}-${active}` : undefined"
        :disabled="!ready" maxlength="200" spellcheck="false" autocomplete="off"
        @click="opened = true" @input="opened = true"
        @keydown.down="step($event, 1)" @keydown.up="step($event, -1)"
        @keydown.enter.prevent.stop="confirm" @keydown.esc.prevent.stop="opened = false" />
    </div>
    <div v-show="shown" class="runtime-search-popup">
      <div v-if="waiting || error || !entries.length" class="runtime-search-message" role="status">
        {{ error || (waiting ? t("loading") : t("empty")) }}
      </div>
      <div :id="listId" ref="list" class="runtime-search-list" role="listbox" :aria-label="t('label')">
        <button v-for="(entry, index) in entries" :id="`${listId}-${index}`" :key="`${entry.kind}:${entry.id ?? entry.node}`"
          type="button" role="option" tabindex="-1" :aria-selected="index === active" :title="t(`kind.${entry.kind}`)"
          @pointerenter="active = index" @pointerdown.prevent @click="choose(entry)">
          <component :is="icons[entry.kind]" :size="14" aria-hidden="true" />
          <span>{{ entry.name }}</span>
          <code :title="entry.path">{{ entry.path }}</code>
        </button>
      </div>
    </div>
  </div>
</template>
