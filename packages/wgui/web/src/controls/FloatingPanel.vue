<script>
const positions = new Map();

function anchorPosition(anchor, rect, view, margin) {
  const { width, height } = rect;
  const maxX = Math.max(margin, view.innerWidth - width - margin);
  const maxY = Math.max(margin, view.innerHeight - height - margin);
  const centerX = Math.max(margin, (view.innerWidth - width) / 2);
  const centerY = Math.max(margin, (view.innerHeight - height) / 2);
  switch (anchor) {
    case "bottom-left":
      return { left: margin, top: maxY };
    case "bottom-center":
      return { left: centerX, top: maxY };
    case "top-right":
      return { left: maxX, top: margin };
    case "top-left":
      return { left: margin, top: margin };
    case "top-center":
      return { left: centerX, top: margin };
    case "center":
      return { left: centerX, top: centerY };
    case "bottom-right":
    default:
      return { left: maxX, top: maxY };
  }
}
</script>

<script setup>
import { Link2 } from "lucide-vue-next";
import { computed, nextTick, onBeforeUnmount, onMounted, ref, watch } from "vue";
import { useLocale } from "../locale.js";
import { moveFocusWithin } from "../panelFocus.js";
import { rowControlsOf } from "../rowNavigation.js";
import { isFieldEditing } from "../fieldEditing.js";
import { isContextMenuOpen } from "./contextMenu.js";

const { t } = useLocale("wgui", "controls");

defineOptions({ inheritAttrs: false });
const props = defineProps({
  anchor: { type: [Object, String], default: "bottom-right" },
  positionKey: { type: String, required: true },
  title: String,
  showHeader: { type: Boolean, default: true },
  packageName: { type: String, default: "" },
  margin: { type: Number, default: null },
  dismissOnOutside: { type: Boolean, default: true },
  dismissOnEscape: { type: Boolean, default: true },
  autofocus: { type: Boolean, default: true },
});
const emit = defineEmits(["dismiss"]);
const panel = ref(null);
const isDomAnchor = computed(() => typeof props.anchor === "object" && props.anchor !== null);
const owner = computed(() => (isDomAnchor.value ? props.anchor.closest?.("[data-wgui-package]") : null));
const teleportTarget = computed(() =>
  isDomAnchor.value ? props.anchor.ownerDocument.body : globalThis.document?.body ?? "body");
const gap = computed(() => props.margin ?? (isDomAnchor.value ? 4 : 12));
const position = ref(null);
const fixed = ref(null);
const moving = ref(false);
const storageKey = computed(() => `wgui.floatingPanel.${props.positionKey}`);
let drag = null;
let suppressClick = false;
let view;
let observer;

function savedPosition() {
  try {
    const saved = JSON.parse(view.localStorage.getItem(storageKey.value));
    if (Number.isFinite(saved?.left) && Number.isFinite(saved?.top)) return saved;
  } catch {}
  return positions.get(storageKey.value);
}

function savePosition(next) {
  fixed.value = next;
  if (next) positions.set(storageKey.value, next);
  else positions.delete(storageKey.value);
  try {
    if (next) view.localStorage.setItem(storageKey.value, JSON.stringify(next));
    else view.localStorage.removeItem(storageKey.value);
  } catch {}
}

function limits() {
  const { width, height } = panel.value.getBoundingClientRect();
  return {
    right: Math.max(gap.value, view.innerWidth - width - gap.value),
    bottom: Math.max(gap.value, view.innerHeight - height - gap.value),
  };
}

function place(left, top, { right, bottom } = limits()) {
  const next = {
    left: Math.max(gap.value, Math.min(left, right)),
    top: Math.max(gap.value, Math.min(top, bottom)),
  };
  if (next.left !== position.value?.left || next.top !== position.value?.top) position.value = next;
}

function fit() {
  if (drag || !panel.value || !view) return;
  if (isDomAnchor.value && !props.anchor.isConnected) return;
  const pinned = fixed.value;
  if (pinned) {
    place(pinned.left, pinned.top);
    return;
  }
  const rect = panel.value.getBoundingClientRect();
  if (!isDomAnchor.value) {
    const { left, top } = anchorPosition(props.anchor, rect, view, gap.value);
    place(left, top);
    return;
  }
  const at = props.anchor.getBoundingClientRect();
  const below = at.bottom + gap.value + rect.height <= view.innerHeight;
  place(at.left, below ? at.bottom + gap.value : at.top - gap.value - rect.height);
}

function attach() {
  savePosition(null);
  void nextTick(fit);
}

function outside(event) {
  const path = event.composedPath();
  if (path.some((node) => node?.classList?.contains?.("wgui-context-menu"))) return;
  if (path.includes(panel.value)) return;
  if (isDomAnchor.value && path.includes(props.anchor)) return;
  emit("dismiss", "outside");
}

function keys(event) {
  if (event.key !== "Escape" || isContextMenuOpen(view) || isFieldEditing(event.target)) return;
  event.preventDefault();
  event.stopPropagation();
  emit("dismiss", "escape");
}

const directions = { ArrowUp: "up", ArrowDown: "down", ArrowLeft: "left", ArrowRight: "right" };

function navigate(event) {
  if (event.defaultPrevented || event.isComposing || event.altKey || event.ctrlKey || event.metaKey ||
      isContextMenuOpen(view)) return;
  const current = event.target;
  if (event.key === "Tab") {
    const controls = rowControlsOf(panel.value).filter((el) => el.checkVisibility({ visibilityProperty: true }));
    if (!controls.length) return;
    const index = controls.indexOf(current);
    const next = index < 0 ? (event.shiftKey ? controls.at(-1) : controls[0]) :
      controls[(index + (event.shiftKey ? -1 : 1) + controls.length) % controls.length];
    event.preventDefault();
    event.stopPropagation();
    next.focus();
    return;
  }

  const direction = directions[event.key];
  if (!direction || event.shiftKey || isFieldEditing(current) || current.matches('input[type="range"]')) return;
  if (moveFocusWithin(panel.value, current, direction)) {
    event.preventDefault();
    event.stopPropagation();
  }
}

watch(() => props.anchor, () => void nextTick(fit));

onMounted(() => {
  view = panel.value.ownerDocument.defaultView;
  fixed.value = savedPosition() ?? null;
  fit();
  if (props.dismissOnOutside) {
    view.addEventListener("click", outside, true);
    if (view !== window) window.addEventListener("click", outside, true);
  }
  if (props.dismissOnEscape) view.addEventListener("keydown", keys, true);
  view.addEventListener("resize", fit);
  if (isDomAnchor.value) view.addEventListener("scroll", fit, true);
  observer = new view.ResizeObserver(fit);
  observer.observe(panel.value, { box: "border-box" });
  if (isDomAnchor.value) {
    observer.observe(props.anchor, { box: "border-box" });
    if (owner.value) observer.observe(owner.value);
  }
  if (props.autofocus) void nextTick(() => panel.value?.focus({ preventScroll: true }));
});

onBeforeUnmount(() => {
  observer?.disconnect();
  if (props.dismissOnOutside) {
    view?.removeEventListener("click", outside, true);
    if (view !== window) window.removeEventListener("click", outside, true);
  }
  if (props.dismissOnEscape) view?.removeEventListener("keydown", keys, true);
  view?.removeEventListener("resize", fit);
  if (isDomAnchor.value) view?.removeEventListener("scroll", fit, true);
});

function start(event, immediate = true) {
  if (event.button !== 0 || drag || event.target.closest("button, a, input, select, textarea")) return;
  if (immediate) event.preventDefault();
  const { left, top } = panel.value.getBoundingClientRect();
  drag = {
    id: event.pointerId,
    startX: event.clientX,
    startY: event.clientY,
    x: event.clientX - left,
    y: event.clientY - top,
    origin: position.value,
    limits: limits(),
    active: immediate,
  };
  if (immediate) {
    event.currentTarget.setPointerCapture(event.pointerId);
    moving.value = true;
  }
}

function startPanel(event) {
  if (!props.showHeader) start(event, false);
}

function move(event) {
  if (!drag || event.pointerId !== drag.id) return;
  if (!drag.active) {
    if (Math.hypot(event.clientX - drag.startX, event.clientY - drag.startY) < 4) return;
    drag.active = true;
    moving.value = true;
    panel.value?.setPointerCapture(event.pointerId);
  }
  place(event.clientX - drag.x, event.clientY - drag.y, drag.limits);
}

function finish(event) {
  if (!drag || event.pointerId !== drag.id) return;
  const wasActive = drag.active;
  if (wasActive && event.type === "pointerup") {
    move(event);
    if (position.value !== drag.origin) {
      place(position.value.left, position.value.top);
      savePosition(position.value);
    }
    suppressClick = true;
    view?.setTimeout(() => { suppressClick = false; }, 0);
  }
  drag = null;
  moving.value = false;
  fit();
}

function suppressDragClick(event) {
  if (!suppressClick) return;
  suppressClick = false;
  event.preventDefault();
  event.stopPropagation();
}
</script>

<template>
  <Teleport :to="teleportTarget">
    <div
      ref="panel"
      v-bind="$attrs"
      class="floating-panel"
      :data-wgui-package="packageName || owner?.dataset.wguiPackage"
      :data-wgui-panel="owner?.dataset.wguiPanel"
      role="dialog"
      tabindex="-1"
      :aria-label="title"
      :style="position ? { left: `${position.left}px`, top: `${position.top}px` } : { visibility: 'hidden' }"
      @keydown="navigate"
      @pointerdown="startPanel"
      @pointermove="move"
      @pointerup="finish"
      @pointercancel="finish"
      @lostpointercapture="finish"
      @click.capture="suppressDragClick"
    >
      <header
        v-if="showHeader"
        class="floating-panel-header"
        :class="{ moving }"
        @pointerdown="start($event, true)"
        @pointermove="move"
        @pointerup="finish"
        @pointercancel="finish"
        @lostpointercapture="finish"
      >
        <span :title="title">{{ title }}</span>
        <slot name="header-actions" />
        <button
          v-if="fixed"
          class="floating-panel-attach"
          type="button"
          :title="isDomAnchor ? t('floating.attach') : t('floating.attach_anchor')"
          :aria-label="isDomAnchor ? t('floating.attach') : t('floating.attach_anchor')"
          @click="attach"
        >
          <Link2 :size="15" />
        </button>
      </header>
      <slot :fixed="Boolean(fixed)" :attach="attach" />
    </div>
  </Teleport>
</template>
