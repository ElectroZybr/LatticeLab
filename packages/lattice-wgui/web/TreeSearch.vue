<script setup lang="ts">
import { FolderTree, Search, SlidersHorizontal, Terminal } from "lucide-vue-next";
import { computed, nextTick, ref, useId, watch } from "vue";
import { useAction, useLocale, useNode, type ExportId, type NodeId } from "wgui";
import { useInspect } from "./inspect.ts";

interface SearchEntry {
  kind: "node" | "param" | "action";
  node: NodeId;
  id?: ExportId;
  name: string;
  path: string;
}

const props = defineProps<{ context: { ready?: boolean; widgetId?: NodeId } }>();
const { t } = useLocale("lattice-wgui", "search");
const { inspectNode } = useInspect();
const icons = { node: FolderTree, param: SlidersHorizontal, action: Terminal } as const;
const widget = useNode({ type: "TitleBarWidget", name: "Lattice-wgui::TreeSearch" });
const search = useAction(() => props.context.widgetId ?? widget.id, "search");
const input = ref<HTMLInputElement | null>(null);
const list = ref<HTMLElement | null>(null);
const query = ref("");
const opened = ref(false);
const waiting = ref(false);
const error = ref<string | null>(null);
const entries = ref<SearchEntry[]>([]);
const active = ref(0);
const listId = useId();
const needle = computed(() => query.value.trim());
const shown = computed(() => opened.value && Boolean(needle.value));
const ready = computed(() => Boolean(props.context.ready) && search.ready);

function errorMessage(failure: unknown): string {
  if (typeof failure === "object" && failure !== null && "message" in failure) return String(failure.message);
  return String(failure);
}

watch([needle, shown, ready], ([text, visible, available], _, cleanup) => {
  entries.value = [];
  active.value = 0;
  error.value = null;
  waiting.value = visible && available;
  if (!waiting.value) return;
  let current = true;
  const view = input.value?.ownerDocument.defaultView ?? window;
  const timer = view.setTimeout(async () => {
    try {
      const [matches] = await search.invoke(text);
      if (current) entries.value = Array.isArray(matches) ? (matches as unknown as SearchEntry[]) : [];
    } catch (failure) {
      if (current) error.value = errorMessage(failure);
    } finally {
      if (current) waiting.value = false;
    }
  }, 55);
  cleanup(() => {
    current = false;
    view.clearTimeout(timer);
  });
});

function choose(entry: SearchEntry | undefined): void {
  if (!entry) return;
  const target = input.value?.ownerDocument.defaultView ?? window;
  opened.value = false;
  query.value = "";
  input.value?.blur();
  inspectNode(entry.node, entry.id, target, { focus: true });
}

async function step(event: KeyboardEvent, direction: number): Promise<void> {
  if ((event.currentTarget as HTMLInputElement).readOnly) return;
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

function confirm(): void {
  if (shown.value) choose(entries.value[active.value]);
  opened.value = false;
}

function leave(event: FocusEvent): void {
  if (!(event.currentTarget as HTMLElement).contains(event.relatedTarget as Node | null)) opened.value = false;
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
