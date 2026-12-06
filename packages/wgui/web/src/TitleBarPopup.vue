<script setup>
import { onBeforeUnmount, onMounted, provide, ref } from "vue";

const props = defineProps({ anchor: { type: Object, required: true }, side: Boolean });
const emit = defineEmits(["back", "dismiss"]);
const popup = ref(null);
const submenu = ref(null);
provide("titleBarSubmenu", submenu);

let view;
let observer;
let hover;
let pointer;

function fit() {
  if (!popup.value || !props.anchor.isConnected) return;
  const anchor = props.anchor.getBoundingClientRect();
  const viewport = popup.value.ownerDocument.documentElement;
  let left = anchor.left;
  let top = anchor.bottom;
  if (!props.side) {
    popup.value.style.maxHeight = "";
    const below = Math.max(0, viewport.clientHeight - anchor.bottom);
    const above = Math.max(0, anchor.top);
    const naturalHeight = popup.value.scrollHeight;
    if (below < naturalHeight && above > below) {
      popup.value.style.maxHeight = `${above}px`;
      top = anchor.top - Math.min(naturalHeight, above);
    } else {
      popup.value.style.maxHeight = `${below}px`;
    }
  }
  const { width, height } = popup.value.getBoundingClientRect();
  if (props.side) {
    const parent = props.anchor.closest(".titlebar-menu-list").getBoundingClientRect();
    if (anchor.bottom <= parent.top || anchor.top >= parent.bottom) {
      emit("dismiss");
      return;
    }
    const rightSpace = viewport.clientWidth - parent.right;
    const leftSpace = parent.left;
    left = rightSpace >= width || rightSpace >= leftSpace ? parent.right : parent.left - width;
    const style = popup.value.ownerDocument.defaultView.getComputedStyle(popup.value);
    top = anchor.top - (parseFloat(style.borderTopWidth) || 0) - (parseFloat(style.paddingTop) || 0);
  }
  popup.value.style.left = `${Math.max(0, Math.min(left, viewport.clientWidth - width))}px`;
  popup.value.style.top = `${Math.max(0, Math.min(top, viewport.clientHeight - height))}px`;
}

function rows() {
  return [...popup.value.querySelectorAll("button:not(:disabled)")].filter((row) =>
    row.closest(".titlebar-menu-list") === popup.value);
}

function focusEdge(direction = 1) {
  rows().at(direction > 0 ? 0 : -1)?.focus({ preventScroll: true });
}

function focusSelected() {
  const buttons = rows();
  const current = buttons.find((button) => button.getAttribute("aria-pressed") === "true");
  (current ?? buttons[0])?.focus({ preventScroll: true });
}

function navigate(direction) {
  view.clearTimeout(hover);
  const buttons = rows();
  if (!buttons.length) return;
  const at = buttons.indexOf(popup.value.ownerDocument.activeElement);
  if (at < 0) focusEdge(direction);
  else buttons[(at + direction + buttons.length) % buttons.length].focus({ preventScroll: true });
  submenu.value = null;
}

function movingTowardSubmenu(event) {
  if (!pointer || submenu.value === null) return false;
  const opened = popup.value.ownerDocument.getElementById(submenu.value);
  if (!opened) return false;
  const bounds = opened.getBoundingClientRect();
  const { clientX: x, clientY: y } = event;
  if (x >= bounds.left && x <= bounds.right) return false;
  const edge = x < bounds.left ? bounds.left : bounds.right;
  const dx = x - pointer.x;
  if ((edge - x) * dx <= 0) return false;
  const crossingY = y + (y - pointer.y) * (edge - x) / dx;
  return crossingY >= bounds.top && crossingY <= bounds.bottom;
}

function point(event) {
  if (event.pointerType !== "mouse") return;
  if (event.target.closest(".titlebar-menu-list") !== popup.value) {
    pointer = undefined;
    view.clearTimeout(hover);
    return;
  }
  const row = event.target.closest("button");
  if (!row || row.contains(event.relatedTarget)) return;
  const next = row.disabled ? null : row.getAttribute("aria-controls");
  view.clearTimeout(hover);
  if (next === submenu.value) return;
  // Only defer switching when the pointer is crossing a row on its way into the open submenu.
  if (movingTowardSubmenu(event)) hover = view.setTimeout(() => { submenu.value = next; }, 140);
  else submenu.value = next;
}

function trackPointer(event) {
  if (event.pointerType === "mouse" && event.target.closest(".titlebar-menu-list") === popup.value)
    pointer = { x: event.clientX, y: event.clientY };
}

function leave(event) {
  if (popup.value.contains(event.relatedTarget)) return;
  pointer = undefined;
  view.clearTimeout(hover);
}

onMounted(() => {
  view = popup.value.ownerDocument.defaultView;
  popup.value.showPopover();
  fit();
  view.addEventListener("resize", fit);
  view.addEventListener("scroll", fit, true);
  observer = new view.ResizeObserver(fit);
  observer.observe(popup.value, { box: "border-box" });
  observer.observe(props.anchor, { box: "border-box" });
});

onBeforeUnmount(() => {
  view.clearTimeout(hover);
  view.removeEventListener("resize", fit);
  view.removeEventListener("scroll", fit, true);
  observer.disconnect();
});

defineExpose({ focusEdge, focusSelected, submenu, el: popup });
</script>

<template>
  <div ref="popup" class="titlebar-menu-list" popover="manual"
    @pointerover="point" @pointermove="trackPointer" @pointerleave="leave" @keydown.down.stop.prevent="navigate(1)"
    @keydown.up.stop.prevent="navigate(-1)" @keydown.home.stop.prevent="focusEdge(1)"
    @keydown.end.stop.prevent="focusEdge(-1)" @keydown.right.stop @keydown.left.stop.prevent="side && emit('back')"
    @keydown.esc.stop.prevent="emit('back')" @keydown.tab="emit('back')">
    <slot />
  </div>
</template>
