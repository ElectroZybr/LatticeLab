<script>
const positions = new Map();
</script>

<script setup>
import { computed, nextTick, onBeforeUnmount, onMounted, ref } from "vue";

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

function savePosition() {
  positions.set(storageKey, position.value);
  try {
    view.localStorage.setItem(storageKey, JSON.stringify(position.value));
  } catch {}
}

function place(left, top) {
  const { width, height } = panel.value.getBoundingClientRect();
  const next = {
    left: Math.max(margin, Math.min(left, view.innerWidth - width - margin)),
    top: Math.max(margin, Math.min(top, view.innerHeight - height - margin)),
  };
  if (next.left !== position.value?.left || next.top !== position.value?.top) position.value = next;
}

function fit() {
  if (position.value) place(position.value.left, position.value.top);
}

function outside(event) {
  const path = event.composedPath();
  if (!path.includes(panel.value) && !path.includes(props.anchor)) emit("dismiss", "outside");
}

function keys(event) {
  if (event.key !== "Escape") return;
  event.preventDefault();
  event.stopPropagation();
  emit("dismiss", "escape");
}

onMounted(() => {
  view = panel.value.ownerDocument.defaultView;
  const saved = savedPosition();
  if (saved) {
    place(saved.left, saved.top);
  } else {
    const at = props.anchor.getBoundingClientRect();
    const { height } = panel.value.getBoundingClientRect();
    const below = at.bottom + margin + height <= view.innerHeight;
    place(at.left, below ? at.bottom + margin : at.top - margin - height);
  }
  view.addEventListener("click", outside, true);
  if (view !== window) window.addEventListener("click", outside, true);
  view.addEventListener("keydown", keys, true);
  view.addEventListener("resize", fit);
  observer = new view.ResizeObserver(fit);
  observer.observe(panel.value);
  void nextTick(() => panel.value?.focus({ preventScroll: true }));
});

onBeforeUnmount(() => {
  observer?.disconnect();
  view?.removeEventListener("click", outside, true);
  if (view !== window) window.removeEventListener("click", outside, true);
  view?.removeEventListener("keydown", keys, true);
  view?.removeEventListener("resize", fit);
});

function start(event) {
  if (event.button !== 0 || drag) return;
  event.preventDefault();
  const { left, top } = panel.value.getBoundingClientRect();
  drag = { id: event.pointerId, x: event.clientX - left, y: event.clientY - top, origin: position.value };
  event.currentTarget.setPointerCapture(event.pointerId);
  moving.value = true;
}

function move(event) {
  if (drag && event.pointerId === drag.id) place(event.clientX - drag.x, event.clientY - drag.y);
}

function finish(event) {
  if (!drag || event.pointerId !== drag.id) return;
  if (event.type === "pointerup") move(event);
  if (position.value !== drag.origin) savePosition();
  drag = null;
  moving.value = false;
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
      </header>
      <slot />
    </div>
  </Teleport>
</template>
