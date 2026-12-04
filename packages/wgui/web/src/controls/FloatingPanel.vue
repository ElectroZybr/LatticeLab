<script>
const positions = new Map();
</script>

<script setup>
import { Link2 } from "lucide-vue-next";
import { computed, nextTick, onBeforeUnmount, onMounted, ref } from "vue";
import { useLocale } from "../locale.js";
import { isContextMenuOpen } from "./contextMenu.js";

const { t } = useLocale("wgui", "controls");

defineOptions({ inheritAttrs: false });
const props = defineProps({
  anchor: { type: Object, required: true },
  positionKey: { type: String, required: true },
  title: String,
});
const emit = defineEmits(["dismiss"]);
const panel = ref(null);
const owner = computed(() => props.anchor.closest("[data-wgui-package]"));
const position = ref(null);
const fixed = ref(null);
const moving = ref(false);
const margin = 4;
const storageKey = `wgui.floatingPanel.${props.positionKey}`;
let drag = null;
let view;
let observer;

function savedPosition() {
  try {
    const saved = JSON.parse(view.localStorage.getItem(storageKey));
    if (Number.isFinite(saved?.left) && Number.isFinite(saved?.top)) return saved;
  } catch {}
  return positions.get(storageKey);
}

function savePosition(next) {
  fixed.value = next;
  if (next) positions.set(storageKey, next);
  else positions.delete(storageKey);
  try {
    if (next) view.localStorage.setItem(storageKey, JSON.stringify(next));
    else view.localStorage.removeItem(storageKey);
  } catch {}
}

function limits() {
  const { width, height } = panel.value.getBoundingClientRect();
  return { right: view.innerWidth - width - margin, bottom: view.innerHeight - height - margin };
}

function place(left, top, { right, bottom } = limits()) {
  const next = {
    left: Math.max(margin, Math.min(left, right)),
    top: Math.max(margin, Math.min(top, bottom)),
  };
  if (next.left !== position.value?.left || next.top !== position.value?.top) position.value = next;
}

function fit() {
  if (drag || !panel.value || !props.anchor.isConnected) return;
  const pinned = fixed.value;
  if (pinned) {
    place(pinned.left, pinned.top);
    return;
  }
  const at = props.anchor.getBoundingClientRect();
  const { height } = panel.value.getBoundingClientRect();
  const below = at.bottom + margin + height <= view.innerHeight;
  place(at.left, below ? at.bottom + margin : at.top - margin - height);
}

function attach() {
  savePosition(null);
  void nextTick(fit);
}

function outside(event) {
  const path = event.composedPath();
  if (path.some((node) => node?.classList?.contains?.("wgui-context-menu"))) return;
  if (!path.includes(panel.value) && !path.includes(props.anchor)) emit("dismiss", "outside");
}

function keys(event) {
  if (event.key !== "Escape" || isContextMenuOpen(view)) return;
  event.preventDefault();
  event.stopPropagation();
  emit("dismiss", "escape");
}

onMounted(() => {
  view = panel.value.ownerDocument.defaultView;
  fixed.value = savedPosition() ?? null;
  fit();
  view.addEventListener("click", outside, true);
  if (view !== window) window.addEventListener("click", outside, true);
  view.addEventListener("keydown", keys, true);
  view.addEventListener("resize", fit);
  view.addEventListener("scroll", fit, true);
  observer = new view.ResizeObserver(fit);
  observer.observe(panel.value, { box: "border-box" });
  observer.observe(props.anchor, { box: "border-box" });
  if (owner.value) observer.observe(owner.value);
  void nextTick(() => panel.value?.focus({ preventScroll: true }));
});

onBeforeUnmount(() => {
  observer?.disconnect();
  view?.removeEventListener("click", outside, true);
  if (view !== window) window.removeEventListener("click", outside, true);
  view?.removeEventListener("keydown", keys, true);
  view?.removeEventListener("resize", fit);
  view?.removeEventListener("scroll", fit, true);
});

function start(event) {
  if (event.button !== 0 || drag || event.target.closest("button")) return;
  event.preventDefault();
  const { left, top } = panel.value.getBoundingClientRect();
  drag = { id: event.pointerId, x: event.clientX - left, y: event.clientY - top, origin: position.value, limits: limits() };
  event.currentTarget.setPointerCapture(event.pointerId);
  moving.value = true;
}

function move(event) {
  if (drag && event.pointerId === drag.id) place(event.clientX - drag.x, event.clientY - drag.y, drag.limits);
}

function finish(event) {
  if (!drag || event.pointerId !== drag.id) return;
  if (event.type === "pointerup") {
    move(event);
    if (position.value !== drag.origin) {
      place(position.value.left, position.value.top);
      savePosition(position.value);
    }
  }
  drag = null;
  moving.value = false;
  fit();
}
</script>

<template>
  <Teleport :to="anchor.ownerDocument.body">
    <div
      ref="panel"
      v-bind="$attrs"
      class="floating-panel"
      :data-wgui-package="owner?.dataset.wguiPackage"
      :data-wgui-panel="owner?.dataset.wguiPanel"
      role="dialog"
      tabindex="-1"
      :aria-label="title"
      :style="position ? { left: `${position.left}px`, top: `${position.top}px` } : { visibility: 'hidden' }"
    >
      <header
        class="floating-panel-header"
        :class="{ moving }"
        @pointerdown="start"
        @pointermove="move"
        @pointerup="finish"
        @pointercancel="finish"
        @lostpointercapture="finish"
      >
        <span :title="title">{{ title }}</span>
        <slot name="header-actions" />
        <button v-if="fixed" class="floating-panel-attach" type="button" :title="t('floating.attach', null, 'Pin to field')"
          :aria-label="t('floating.attach', null, 'Pin to field')" @click="attach"><Link2 :size="15" /></button>
      </header>
      <slot />
    </div>
  </Teleport>
</template>
