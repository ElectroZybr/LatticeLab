<script setup>
import { computed, nextTick, onBeforeUnmount, provide, ref, shallowReactive, watch } from "vue";
import { client } from "../client.js";
import { useLocale } from "../locale.js";
import TitleBarEntry from "../TitleBarEntry.vue";
import TitleBarPopup from "../TitleBarPopup.vue";
import { normalizeMenuItems } from "./contextMenu.js";

defineOptions({ inheritAttrs: false });

const props = defineProps({
  x: { type: Number, required: true },
  y: { type: Number, required: true },
  items: { type: Array, required: true },
  target: { type: Object, default: null },
  label: { type: String, default: "" },
  minWidth: { type: Number, default: null },
  initialIndex: { type: Number, default: -1 },
  anchor: { type: Object, default: null },
  context: { type: Object, default: null },
});
const emit = defineEmits(["select", "dismiss"]);

const { t } = useLocale("wgui", "controls");
const popupRef = ref(null);
const values = shallowReactive(new Map());
const subscriptions = new Map();
provide("titleBarValues", values);

const normalized = computed(() => normalizeMenuItems(props.items));
const hostDocument = computed(() => {
  if (props.target?.ownerDocument) return props.target.ownerDocument;
  if (props.target?.body) return props.target;
  return props.target?.document ?? document;
});
const owner = computed(() => props.target?.closest?.("[data-wgui-package]") ?? null);
const entryContext = computed(() => ({
  ready: client.getState().connected,
  ...(props.context ?? {}),
}));

function parameterIds(items, ids = new Set()) {
  for (const item of items) {
    if (item.kind === "group") parameterIds(item.items, ids);
    else if ((item.kind === "choice" || item.kind === "toggle") && item.export != null) ids.add(item.export);
    else if (item.kind === "action" && item.enabledBy != null) ids.add(item.enabledBy);
  }
  return ids;
}

watch(normalized, (items) => {
  const ids = parameterIds(items);
  for (const [id, stop] of subscriptions) {
    if (ids.has(id)) continue;
    stop();
    subscriptions.delete(id);
    values.delete(id);
  }
  for (const id of ids) {
    if (subscriptions.has(id)) continue;
    subscriptions.set(id, client.watch(id, (value, link) => values.set(id, { value, link })));
  }
}, { immediate: true });

onBeforeUnmount(() => {
  for (const stop of subscriptions.values()) stop();
  subscriptions.clear();
});

function handleOutside(event) {
  const el = popupRef.value?.el;
  const path = event.composedPath();
  if (!el || path.includes(el)) return;
  if (props.anchor && path.includes(props.anchor)) return;
  emit("dismiss", "outside");
}

function handleKeys(event) {
  const el = popupRef.value?.el;
  const doc = hostDocument.value;
  if (!el || !doc) return;
  const inMenu = doc.activeElement?.closest?.(".titlebar-menu-list");
  if (inMenu && el.contains(inMenu)) return;

  if (event.key === "Escape") {
    event.preventDefault();
    event.stopPropagation();
    emit("dismiss", "escape");
    return;
  }
  if (event.key === "Tab") {
    emit("dismiss", "tab");
    return;
  }
  if (event.key === "ArrowDown" || event.key === "Home") {
    event.preventDefault();
    event.stopPropagation();
    popupRef.value?.focusEdge(1);
    return;
  }
  if (event.key === "ArrowUp" || event.key === "End") {
    event.preventDefault();
    event.stopPropagation();
    popupRef.value?.focusEdge(-1);
  }
}

watch([() => props.x, () => props.y, normalized, () => props.initialIndex], async () => {
  await nextTick();
  popupRef.value?.fit?.();
  if (props.initialIndex >= 0) popupRef.value?.focusIndex(props.initialIndex);
}, { immediate: true, flush: "post" });

watch([() => popupRef.value?.el, hostDocument], ([element, doc], _, onCleanup) => {
  if (!element || !doc) return;
  const view = doc.defaultView;
  const dismissResize = () => emit("dismiss", "resize");
  const dismissBlur = () => emit("dismiss", "blur");
  view?.addEventListener("pointerdown", handleOutside, true);
  if (view && view !== window) window.addEventListener("pointerdown", handleOutside, true);
  view?.addEventListener("keydown", handleKeys, true);
  view?.addEventListener("blur", dismissBlur);
  view?.addEventListener("resize", dismissResize);
  onCleanup(() => {
    view?.removeEventListener("pointerdown", handleOutside, true);
    if (view && view !== window) window.removeEventListener("pointerdown", handleOutside, true);
    view?.removeEventListener("keydown", handleKeys, true);
    view?.removeEventListener("blur", dismissBlur);
    view?.removeEventListener("resize", dismissResize);
  });
}, { flush: "post" });

function handleDone(item) {
  if (item) emit("select", item);
  emit("dismiss", "select");
}
</script>

<template>
  <Teleport :to="hostDocument.body">
    <TitleBarPopup
      ref="popupRef"
      v-bind="$attrs"
      class="wgui-context-menu"
      :anchor="anchor"
      :x="x"
      :y="y"
      :min-width="minWidth"
      :label="label || t('context_menu.aria')"
      :data-wgui-package="owner?.dataset.wguiPackage"
      :data-wgui-panel="owner?.dataset.wguiPanel"
      @mousedown.prevent
      @contextmenu.prevent.stop
      @back="emit('dismiss', 'escape')"
      @dismiss="emit('dismiss', 'outside')"
    >
      <TitleBarEntry
        v-for="(item, index) in normalized"
        :key="item.id ?? `${index}-${item.label ?? 'sep'}`"
        :entry="item"
        :context="entryContext"
        @done="handleDone"
      />
    </TitleBarPopup>
  </Teleport>
</template>
